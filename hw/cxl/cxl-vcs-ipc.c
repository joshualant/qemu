/*
 * CXL VCS Switch IPC — inter-QEMU fabric manager protocol
 *
 * Copyright(C) 2026 University of Manchester.
 * Author: Joshua Lant <joshualant@gmail.com>.
 *
 * SPDX-License-Identifier: GPL-v2-only
 */

#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "hw/cxl/cxl_vcs_switch.h"
#include "hw/cxl/cxl_device.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>

/* Read exactly len bytes; returns false on EOF or error. */
static bool read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n <= 0) {
            return false;
        }
        p   += n;
        len -= n;
    }
    return true;
}

//static bool write_full(int fd, const void *buf, size_t len)
//{
//    const uint8_t *p = buf;
//    while (len > 0) {
//        ssize_t n = write(fd, p, len);
//        if (n <= 0) {
//            return false;
//        }
//        p   += n;
//        len -= n;
//    }
//    return true;
//}

static void ipc_send_response(int fd, CXLIPCHdr *req_hdr,
                               void *payload, uint16_t length)
{
    CXLIPCHdr resp_hdr = {
        .opcode = req_hdr->opcode,
        .seq    = req_hdr->seq,
        .flags  = CXL_IPC_FLAG_RESPONSE,
        .length = length,
    };
    struct iovec iov[2] = {
        { &resp_hdr, sizeof(resp_hdr) },
        { payload,   length           },
    };
    writev(fd, iov, 2);
}

/*
 * Shared receive loop — runs on both master and satellite sides after a
 * connection is established.  Handles three message kinds:
 *
 *   RESPONSE  — reply to a command we sent; signals the waiting sender.
 *   EVENT     — peer notifying us of a state change; updates local VCS state.
 *   (else)    — command from peer; execute locally under BQL, send response.
 */
static void ipc_recv_loop(CXLVCSIpcConn *conn, int fd)
{
    CXLVCSSwitch *sw = conn->sw;

    while (conn->running) {
        CXLIPCHdr hdr;
        if (!read_full(fd, &hdr, sizeof(hdr))) {
            break;
        }

        uint8_t *payload = g_malloc0(hdr.length > 0 ? hdr.length : 1);
        if (!read_full(fd, payload, hdr.length)) {
            g_free(payload);
            break;
        }

        if (hdr.flags & CXL_IPC_FLAG_RESPONSE) {
            CXLIPCResponsePayload *resp = (void *)payload;
            qemu_mutex_lock(&conn->lock);
            conn->pending_retcode   = resp->ret_code;
            conn->response_received = true;
            qemu_cond_signal(&conn->response_ready);
            qemu_mutex_unlock(&conn->lock);

        } else if (hdr.flags & CXL_IPC_FLAG_EVENT) {
            CXLIPCEventPayload *evt = (void *)payload;
            bql_lock();
            if (sw->usp_ppbs[evt->vcs_id] &&
                sw->usp_ppbs[evt->vcs_id]->info->vppbs[evt->vppb_id]) {
                CXLVPPBInfo *vppb =
                    sw->usp_ppbs[evt->vcs_id]->info->vppbs[evt->vppb_id];
                vppb->binding_status = evt->new_status;
                vppb->bound_port_id  = evt->bound_port_id;
                vppb->bound_ld_id    = evt->bound_ld_id;
            }
            bql_unlock();

        } else {
            void    *resp_data  = NULL;
            uint16_t resp_len   = 0;
            uint16_t ret        = CXL_MBOX_UNSUPPORTED;
            bool     send_event = false;
            uint8_t  ev_vcs_id  = 0;
            uint8_t  ev_vppb_id = 0;
            uint8_t  ev_status  = 0;
            uint8_t  ev_port_id = 0;
            uint8_t  ev_ld_id   = 0;

            bql_lock();
            switch (hdr.opcode) {
            case CXL_IPC_OPCODE_BIND: {
                CXLIPCBindPayload *req = (void *)payload;
                ret = cxl_vcs_bind_vppb(sw, req->vcs_id, req->vppb_id,
                                         req->dsp_ppb_id, req->ld_id);
                if (ret == CXL_MBOX_SUCCESS && sw->usp_ppbs[req->vcs_id]) {
                    CXLVPPBInfo *v =
                        sw->usp_ppbs[req->vcs_id]->info->vppbs[req->vppb_id];
                    if (v) {
                        send_event = true;
                        ev_vcs_id  = req->vcs_id;
                        ev_vppb_id = req->vppb_id;
                        ev_status  = v->binding_status;
                        ev_port_id = v->bound_port_id;
                        ev_ld_id   = v->bound_ld_id;
                    }
                }
                break;
            }
            case CXL_IPC_OPCODE_UNBIND: {
                CXLIPCUnbindPayload *req = (void *)payload;
                ret = cxl_vcs_unbind_vppb(sw, req->vcs_id, req->vppb_id,
                                           req->option);
                if (ret == CXL_MBOX_SUCCESS) {
                    CXLVPPBInfo *v = sw->usp_ppbs[req->vcs_id] ?
                        sw->usp_ppbs[req->vcs_id]->info->vppbs[req->vppb_id] : NULL;
                    send_event = true;
                    ev_vcs_id  = req->vcs_id;
                    ev_vppb_id = req->vppb_id;
                    ev_status  = v ? v->binding_status
                                   : CXL_VPPB_BINDING_STATUS_UNBOUND;
                    ev_port_id = v ? v->bound_port_id : 0;
                    ev_ld_id   = v ? v->bound_ld_id   : 0;
                }
                break;
            }
            case CXL_IPC_OPCODE_GET_VCS_INFO: {
                CXLIPCGetVCSInfoReqPayload *req = (void *)payload;
                CXLIPCGetVCSInfoRespPayload *resp =
                    g_new0(CXLIPCGetVCSInfoRespPayload, 1);
                uint8_t vid = req->vcs_id;
                if (sw->usp_ppbs[vid] && sw->usp_ppbs[vid]->usp != NULL) {
                    CXLVCSInfoBlock *info = sw->usp_ppbs[vid]->info;
                    resp->ret_code  = CXL_MBOX_SUCCESS;
                    resp->vcs_id    = info->vcs_id;
                    resp->vcs_state = info->vcs_state;
                    resp->num_vppbs = info->num_vppbs;
                    for (int j = 0;
                         j < info->num_vppbs && j < CXL_MAX_VPPB_PER_VCS; j++) {
                        if (info->vppbs[j]) {
                            resp->vppbs[j].binding_status =
                                info->vppbs[j]->binding_status;
                            resp->vppbs[j].bound_port_id =
                                info->vppbs[j]->bound_port_id;
                            resp->vppbs[j].bound_ld_id =
                                info->vppbs[j]->bound_ld_id;
                        }
                    }
                } else {
                    resp->ret_code = CXL_MBOX_INVALID_INPUT;
                }
                resp_data = resp;
                resp_len  = sizeof(*resp);
                ret       = resp->ret_code;
                break;
            }
            default:
                break;
            }
            bql_unlock();

            if (send_event) {
                cxl_vcs_ipc_send_event(conn, ev_vcs_id, ev_vppb_id,
                                       ev_status, ev_port_id, ev_ld_id);
            }

            if (resp_data) {
                ipc_send_response(fd, &hdr, resp_data, resp_len);
                g_free(resp_data);
            } else {
                CXLIPCResponsePayload std = { .ret_code = ret };
                ipc_send_response(fd, &hdr, &std, sizeof(std));
            }
        }

        g_free(payload);
    }
}

static void ipc_sync_vcs_info(CXLVCSIpcConn *conn, int fd)
{
    CXLIPCHdr req_hdr = {
        .opcode = CXL_IPC_OPCODE_GET_VCS_INFO,
        .seq    = conn->next_seq++,
        .flags  = 0,
        .length = sizeof(CXLIPCGetVCSInfoReqPayload),
    };
    CXLIPCGetVCSInfoReqPayload req_pl = { .vcs_id = conn->remote_vcs_id };
    struct iovec iov[2] = {
        { &req_hdr, sizeof(req_hdr) },
        { &req_pl,  sizeof(req_pl)  },
    };
    if (writev(fd, iov, 2) < 0) {
        return;
    }

    CXLIPCHdr resp_hdr;
    if (!read_full(fd, &resp_hdr, sizeof(resp_hdr))) {
        return;
    }
    if (!(resp_hdr.flags & CXL_IPC_FLAG_RESPONSE) ||
        resp_hdr.opcode != CXL_IPC_OPCODE_GET_VCS_INFO ||
        resp_hdr.length != sizeof(CXLIPCGetVCSInfoRespPayload)) {
        return;
    }

    CXLIPCGetVCSInfoRespPayload resp;
    if (!read_full(fd, &resp, sizeof(resp))) {
        return;
    }
    if (resp.ret_code != CXL_MBOX_SUCCESS) {
        return;
    }

    bql_lock();
    CXLUpstreamPPB *uppb = conn->sw->usp_ppbs[conn->remote_vcs_id];
    if (uppb && uppb->usp == NULL) {
        CXLVCSInfoBlock *info = uppb->info;
        info->vcs_state = resp.vcs_state;
        info->num_vppbs = resp.num_vppbs;
        for (int i = 0; i < resp.num_vppbs && i < CXL_MAX_VPPB_PER_VCS; i++) {
            if (!info->vppbs[i]) {
                info->vppbs[i] = g_new0(CXLVPPBInfo, 1);
            }
            info->vppbs[i]->binding_status = resp.vppbs[i].binding_status;
            info->vppbs[i]->bound_port_id  = resp.vppbs[i].bound_port_id;
            info->vppbs[i]->bound_ld_id    = resp.vppbs[i].bound_ld_id;
        }
    }
    bql_unlock();
}

/*
 * Server (FM/master) thread.  Loops on accept() so the peer can reconnect.
 * Once connected, runs the shared recv loop which handles responses coming
 * back from the satellite (unblocking ipc_send_request) and any commands
 * the satellite initiates toward us.
 */
static void *ipc_server_thread(void *opaque)
{
    CXLVCSIpcConn *conn = opaque;

    while (conn->running) {
        int client_fd = accept(conn->listen_fd, NULL, NULL);
        if (client_fd < 0) {
            if (conn->running) {
                error_report("cxl-vcs-ipc: accept failed: %s", strerror(errno));
            }
            break;
        }

        conn->fd = client_fd;
        ipc_sync_vcs_info(conn, client_fd);
        ipc_recv_loop(conn, client_fd);
        conn->fd = -1;
        close(client_fd);
    }
    return NULL;
}

/*
 * Client (satellite) thread.  Continuously retries until it can connect,
 * then runs the shared recv loop which handles commands arriving from the
 * FM (executing them locally and responding) and any events.
 */
static void *ipc_client_thread(void *opaque)
{
    CXLVCSIpcConn *conn = opaque;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", conn->path);

    while (conn->running) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            error_report("cxl-vcs-ipc: socket: %s", strerror(errno));
            break;
        }

        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            close(fd);
            g_usleep(CXL_IPC_RETRY_MS * 1000);
            continue;
        }

        conn->fd = fd;
        ipc_recv_loop(conn, fd);
        conn->fd = -1;
        close(fd);
    }
    return NULL;
}

void cxl_vcs_ipc_conn_server_start(CXLVCSIpcConn *conn, const char *path,
                                    struct CXLVCSSwitch *sw)
{
    struct sockaddr_un addr;

    conn->path               = g_strdup(path);
    conn->listen_fd          = -1;
    conn->fd                 = -1;
    conn->is_server          = true;
    conn->running            = true;
    conn->next_seq           = 0;
    conn->response_received  = false;
    conn->sw                 = sw;
    qemu_mutex_init(&conn->lock);
    qemu_cond_init(&conn->response_ready);

    conn->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (conn->listen_fd < 0) {
        error_report("cxl-vcs-ipc: socket: %s", strerror(errno));
        return;
    }

    int opt = 1;
    setsockopt(conn->listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    unlink(path);

    if (bind(conn->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        error_report("cxl-vcs-ipc: bind %s: %s", path, strerror(errno));
        close(conn->listen_fd);
        conn->listen_fd = -1;
        return;
    }

    if (listen(conn->listen_fd, 1) < 0) {
        error_report("cxl-vcs-ipc: listen: %s", strerror(errno));
        close(conn->listen_fd);
        conn->listen_fd = -1;
        return;
    }

    qemu_thread_create(&conn->thread, "cxl-vcs-ipc-server",
                       ipc_server_thread, conn, QEMU_THREAD_JOINABLE);
}

void cxl_vcs_ipc_conn_client_start(CXLVCSIpcConn *conn, const char *path,
                                    struct CXLVCSSwitch *sw)
{
    conn->path               = g_strdup(path);
    conn->listen_fd          = -1;
    conn->fd                 = -1;
    conn->is_server          = false;
    conn->running            = true;
    conn->next_seq           = 0;
    conn->response_received  = false;
    conn->sw                 = sw;
    qemu_mutex_init(&conn->lock);
    qemu_cond_init(&conn->response_ready);

    qemu_thread_create(&conn->thread, "cxl-vcs-ipc-client",
                       ipc_client_thread, conn, QEMU_THREAD_JOINABLE);
}

void cxl_vcs_ipc_conn_stop(CXLVCSIpcConn *conn)
{
    if (!conn->running) {
        return;
    }
    conn->running = false;
    if (conn->fd >= 0) {
        shutdown(conn->fd, SHUT_RDWR);
    }
    if (conn->listen_fd >= 0) {
        close(conn->listen_fd);
        conn->listen_fd = -1;
    }
    qemu_thread_join(&conn->thread);
    if (conn->fd >= 0) {
        close(conn->fd);
        conn->fd = -1;
    }
    qemu_cond_destroy(&conn->response_ready);
    qemu_mutex_destroy(&conn->lock);
    g_free(conn->path);
    conn->path = NULL;
}

static uint16_t ipc_send_request(CXLVCSIpcConn *conn,
                                  CXLIPCHdr *hdr, void *payload, size_t pl_len)
{
    if (conn->fd < 0) {
        return CXL_MBOX_INTERNAL_ERROR;
    }

    struct iovec iov[2] = {
        { hdr,     sizeof(*hdr) },
        { payload, pl_len       },
    };

    qemu_mutex_lock(&conn->lock);
    conn->response_received = false;
    qemu_mutex_unlock(&conn->lock);

    bql_unlock();

    if (writev(conn->fd, iov, 2) != (ssize_t)(sizeof(*hdr) + pl_len)) {
        bql_lock();
        return CXL_MBOX_INTERNAL_ERROR;
    }

    qemu_mutex_lock(&conn->lock);
    while (!conn->response_received) {
        if (!qemu_cond_timedwait(&conn->response_ready, &conn->lock,
                                  CXL_IPC_TIMEOUT_MS)) {
            qemu_mutex_unlock(&conn->lock);
            bql_lock();
            return CXL_MBOX_INTERNAL_ERROR;
        }
    }
    uint16_t ret = conn->pending_retcode;
    conn->response_received = false;
    qemu_mutex_unlock(&conn->lock);

    bql_lock();
    return ret;
}

uint16_t cxl_vcs_ipc_send_bind(CXLVCSIpcConn *conn, uint8_t vcs_id,
                                uint8_t vppb_id, uint8_t dsp_ppb_id,
                                uint16_t ld_id)
{
    CXLIPCHdr hdr = {
        .opcode = CXL_IPC_OPCODE_BIND,
        .seq    = conn->next_seq++,
        .flags  = 0,
        .length = sizeof(CXLIPCBindPayload),
    };
    CXLIPCBindPayload pl = {
        .vcs_id     = vcs_id,
        .vppb_id    = vppb_id,
        .dsp_ppb_id = dsp_ppb_id,
        .ld_id      = ld_id,
    };
    return ipc_send_request(conn, &hdr, &pl, sizeof(pl));
}

uint16_t cxl_vcs_ipc_send_unbind(CXLVCSIpcConn *conn, uint8_t vcs_id,
                                  uint8_t vppb_id, uint16_t option)
{
    CXLIPCHdr hdr = {
        .opcode = CXL_IPC_OPCODE_UNBIND,
        .seq    = conn->next_seq++,
        .flags  = 0,
        .length = sizeof(CXLIPCUnbindPayload),
    };
    CXLIPCUnbindPayload pl = {
        .vcs_id  = vcs_id,
        .vppb_id = vppb_id,
        .option  = option,
    };
    return ipc_send_request(conn, &hdr, &pl, sizeof(pl));
}

void cxl_vcs_ipc_send_event(CXLVCSIpcConn *conn, uint8_t vcs_id,
                             uint8_t vppb_id, uint8_t new_status,
                             uint8_t bound_port_id, uint8_t bound_ld_id)
{
    if (conn->fd < 0) { return; }
    CXLIPCHdr hdr = {
        .opcode = CXL_IPC_OPCODE_EVENT,
        .seq    = 0,
        .flags  = CXL_IPC_FLAG_EVENT,
        .length = sizeof(CXLIPCEventPayload),
    };
    CXLIPCEventPayload pl = {
        .vcs_id        = vcs_id,
        .vppb_id       = vppb_id,
        .new_status    = new_status,
        .bound_port_id = bound_port_id,
        .bound_ld_id   = bound_ld_id,
    };
    struct iovec iov[2] = {
        { &hdr, sizeof(hdr) },
        { &pl,  sizeof(pl)  },
    };
    writev(conn->fd, iov, 2);
}
