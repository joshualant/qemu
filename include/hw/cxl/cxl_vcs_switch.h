/*
 * CXL VCS Capable Switch Object Header
 *
 * Copyright(C) 2026 University of Manchester
 * Author: Joshua Lant <joshualant@gmail.com>.
 *
 * This work is licensed under the terms of the GNU GPL, version 2. See the
 * COPYING file in the top-level directory.
 *
 * SPDX-License-Identifier: GPL-v2-only
 */

#ifndef CXL_VCS_SWITCH_H
#define CXL_VCS_SWITCH_H

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "qom/object_interfaces.h"
#include "hw/pci-bridge/cxl_upstream_port.h"
#include "hw/pci-bridge/cxl_downstream_port.h"
#include "include/hw/cxl/cxl_device.h"
#include "qemu/osdep.h"
#include "qemu/thread.h"
#include "qapi/qapi-visit-qom.h"
#include "system/system.h"


#define TYPE_CXL_VCS_SWITCH "cxl-vcs-switch"
OBJECT_DECLARE_TYPE(CXLVCSSwitch, CXLVCSSwitchClass, CXL_VCS_SWITCH);

#define CXL_VPPB_BINDING_STATUS_UNBOUND        0x00
#define CXL_VPPB_BINDING_STATUS_IN_PROGRESS    0x01
#define CXL_VPPB_BINDING_STATUS_BOUND_PORT     0x02
#define CXL_VPPB_BINDING_STATUS_BOUND_LD       0x03
#define CXL_VPPB_BINDING_STATUS_BOUND_PID      0x04

#define CXL_VPPB_UNBIND_WAIT_FOR_LINK_DOWN      0x0
#define CXL_VPPB_UNBIND_MANAGED_HOT_REMOVE      0x1
#define CXL_VPPB_UNBIND_SURPRISE_HOT_REMOVE     0x2

#define CXL_UNSUPPORTED_LD_ID 0xFFFF
#define CXL_INVALID_BOUND_LD_ID 0xFF

#define CXL_VCS_STATE_INVALID_ID        0xFF
#define CXL_VCS_STATE_DISABLED 0x0
#define CXL_VCS_STATE_ENABLED 0x1

#define CXL_MAX_VCS_PORTS 0x8
#define CXL_MAX_VPPB_PER_VCS 0x8
#define CXL_MAX_USP_PPBS CXL_MAX_VCS_PORTS
#define CXL_MAX_DSP_PPBS CXL_MAX_VPPB_PER_VCS

#define CXL_MAX_PPBS (CXL_MAX_USP_PPBS + CXL_MAX_DSP_PPBS)
#define VPPB_LIST_LIMIT 8

// IPC Related Definitions

#define CXL_IPC_FLAG_RESPONSE  0x01
#define CXL_IPC_FLAG_EVENT     0x02

#define CXL_IPC_OPCODE_GET_VCS_INFO  0x5200
#define CXL_IPC_OPCODE_BIND    0x5201
#define CXL_IPC_OPCODE_UNBIND  0x5202


#define CXL_IPC_OPCODE_EVENT   0x0000

#define CXL_IPC_TIMEOUT_MS     5000
#define CXL_IPC_RETRY_MS       1000

/* IPC related struct definitions*/

typedef struct CXLVCSSwitch CXLVCSSwitch;

typedef struct CXLIPCVPPBState {
    uint8_t binding_status;
    uint8_t bound_port_id;
    uint8_t bound_ld_id;
    uint8_t pad;
} QEMU_PACKED CXLIPCVPPBState;

typedef struct CXLIPCGetVCSInfoReqPayload {
    uint8_t vcs_id;
    uint8_t pad[7];
} QEMU_PACKED CXLIPCGetVCSInfoReqPayload;

typedef struct CXLIPCGetVCSInfoRespPayload {
    uint16_t ret_code;
    uint8_t  vcs_id;
    uint8_t  vcs_state;
    uint8_t  num_vppbs;
    uint8_t  pad[3];
    CXLIPCVPPBState vppbs[CXL_MAX_VPPB_PER_VCS];
} QEMU_PACKED CXLIPCGetVCSInfoRespPayload;

typedef struct CXLIPCHdr {
    uint16_t opcode;
    uint8_t  seq;
    uint8_t  flags;
    uint16_t length;
    uint16_t pad;
} QEMU_PACKED CXLIPCHdr;

typedef struct CXLIPCBindPayload {
    uint8_t  vcs_id;
    uint8_t  vppb_id;
    uint8_t  dsp_ppb_id;
    uint8_t  pad;
    uint16_t ld_id;
    uint16_t pad2;
} QEMU_PACKED CXLIPCBindPayload;

typedef struct CXLIPCUnbindPayload {
    uint8_t  vcs_id;
    uint8_t  vppb_id;
    uint16_t option;
    uint32_t pad;
} QEMU_PACKED CXLIPCUnbindPayload;

typedef struct CXLIPCResponsePayload {
    uint16_t ret_code;
    uint16_t pad[3];
} QEMU_PACKED CXLIPCResponsePayload;

typedef struct CXLIPCEventPayload {
    uint8_t  vcs_id;
    uint8_t  vppb_id;
    uint8_t  new_status;
    uint8_t  bound_port_id;
    uint8_t  bound_ld_id;
    uint8_t  pad[3];
} QEMU_PACKED CXLIPCEventPayload;

typedef struct CXLVCSIpcConn {
    CXLVCSSwitch *sw;
    char        *path;
    int          listen_fd;   /* satellite only */
    int          fd;          /* active connection, -1 if disconnected */
    bool         is_server;
    bool         running;
    uint8_t      next_seq;
    QemuThread   thread;
    QemuMutex    lock;
    QemuCond     response_ready;
    uint16_t     pending_retcode;
    bool         response_received;
    uint8_t      remote_vcs_id;
} CXLVCSIpcConn;


/* Switch objcect struct definitions*/

struct CXLVCSSwitchClass {
    ObjectClass parent_class;
    void (*identify_switch_device)(CXLVCSSwitch *sw);
    void (*get_physical_port_state)(CXLVCSSwitch *sw);
    void (*physical_port_control)(CXLVCSSwitch *sw);
    void (*get_virtual_switch_info)(CXLVCSSwitch *sw);
    CXLRetCode (*bind_vppb)(CXLVCSSwitch *sw, uint8_t vcs_id, uint8_t vppb_id,
            uint8_t dsppb_id, uint16_t ld_id);
    CXLRetCode (*unbind_vppb)(CXLVCSSwitch *sw, uint8_t vcs_id, uint8_t vppb_id,
            uint16_t option);
};

/* CXL r3.2 Table 7-32: Get Virtual CXL Switch Info VCS Info Block Format */
typedef struct CXLVPPBInfo {
        PCIDevice *dsp;
        uint8_t binding_status;
        uint8_t bound_port_id;
        uint8_t bound_ld_id;
        uint8_t rsv1;
} CXLVPPBInfo;

typedef struct CXLVCSInfoBlock {
        uint8_t vcs_id;
        uint8_t vcs_state;
        uint8_t usp_id;
        uint8_t num_vppbs;
        struct CXLVPPBInfo *vppbs[CXL_MAX_VPPB_PER_VCS];
} CXLVCSInfoBlock;

/* Physical Upstream and Downstream PCI-PCI Bridge (PPBs) structs */
typedef struct CXLUpstreamPPB {
    CXLUpstreamPort   *usp;
    struct CXLVCSInfoBlock *info;
    // Is this PPB local to a FM CCI Mailbox?
    bool is_local_fm;
    char *remote_socket_path;
    char *local_id;
} CXLUpstreamPPB;

typedef struct CXLDownstreamPPB {
    DeviceState *dev;
    PCIDevice   *pdev;
    // store opts and json in case of simple device hiding.
    QDict       *opts;
    bool        from_json;
    bool        is_bound;
    uint8_t     bound_vcs_id;
    uint8_t     bound_vppb_id;
} CXLDownstreamPPB;

typedef struct CXLVCSSwitch {
    Object parent;
    uint8_t num_usp_ppbs;
    uint8_t num_dsp_ppbs;
    uint8_t num_vppbs_per_vcs;
    char *full_ipc_path;
    CXLCCI swcci;
    CXLCCI mctpcci;
    PCIDevice *cci_intf;
    DeviceState *mctp_intf;
    DeviceListener listener;
    CXLUpstreamPPB *usp_ppbs[CXL_MAX_USP_PPBS];
    CXLDownstreamPPB *dsp_ppbs[CXL_MAX_DSP_PPBS];
    // true if FM is in this guest, false if remote FM.
    bool guest_local_fm;
    // bitvector map for local/remote VCS connections (to this guest!)
    bool guest_local_vcs[CXL_MAX_VCS_PORTS];
    // IPC related fields
    CXLVCSSwitchUSPOptionsList *usp_opts;   /* parsed from usps property */
    char *client_ipc_socket_path;                         /* satellite: listen path */
    char *server_ipc_socket_paths[CXL_MAX_VCS_PORTS]; /* master: per-VCS paths */
    CXLVCSIpcConn *ipc_conns[CXL_MAX_VCS_PORTS];
    uint8_t num_ipc_conns;
    Notifier machine_done;
} CXLVCSSwitch;

// Called by USP/DSP/EP CXL devices to build the VCS structures.
void cxl_vcs_register_vppb(CXLVCSSwitch *sw, CXLUpstreamPort *usp,
        CXLDownstreamPort *dsp, Error **errp);
void cxl_vcs_register_dsppb(CXLVCSSwitch *sw, const QDict *opts,
        bool from_json, Error **errp);
void cxl_vcs_register_qdict_dsppb(CXLVCSSwitch *sw, const QDict *opts,
        bool from_json, Error **errp);
bool cxl_vcs_hide_device_listener(DeviceListener *listener,
        const QDict *device_opts, bool from_json, Error **errp);


// Called by the CCI mailbox utils for FMAPI control of VCS.
CXLRetCode cxl_vcs_bind_vppb(CXLVCSSwitch *sw, uint8_t vcs_id, uint8_t vppb_id,
        uint8_t dsppb_id, uint16_t ld_id);
CXLRetCode cxl_vcs_unbind_vppb(CXLVCSSwitch *sw, uint8_t vcs_id,
        uint8_t vppb_id, uint16_t option);
void cxl_vcs_identify_switch_device(CXLVCSSwitch *sw);
void cxl_vcs_get_physical_port_state(CXLVCSSwitch *sw);
void cxl_vcs_physical_port_control(CXLVCSSwitch *sw);
void cxl_vcs_get_virtual_switch_info(CXLVCSSwitch *sw);

// IPC functions
void cxl_vcs_ipc_conn_server_start(CXLVCSIpcConn *conn, const char *path,
                                    struct CXLVCSSwitch *sw);
void cxl_vcs_ipc_conn_client_start(CXLVCSIpcConn *conn, const char *path,
                                    struct CXLVCSSwitch *sw);
void cxl_vcs_ipc_conn_stop(CXLVCSIpcConn *conn);

uint16_t cxl_vcs_ipc_send_bind(CXLVCSIpcConn *conn, uint8_t vcs_id,
                                uint8_t vppb_id, uint8_t dsp_ppb_id,
                                uint16_t ld_id);
uint16_t cxl_vcs_ipc_send_unbind(CXLVCSIpcConn *conn, uint8_t vcs_id,
                                  uint8_t vppb_id, uint16_t option);
void cxl_vcs_ipc_send_event(CXLVCSIpcConn *conn, uint8_t vcs_id,
                             uint8_t vppb_id, uint8_t new_status,
                             uint8_t bound_port_id, uint8_t bound_ld_id);


#endif /* CXL_VCS_SWITCH_H */
