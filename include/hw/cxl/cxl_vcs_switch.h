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
    CXLCCI swcci;
    CXLCCI mctpcci;
    DeviceListener listener;
    CXLUpstreamPPB *usp_ppbs[CXL_MAX_USP_PPBS];
    CXLDownstreamPPB *dsp_ppbs[CXL_MAX_DSP_PPBS];
    // true if FM is in this guest, false if remote FM.
    bool local_fm;
} CXLVCSSwitch;

// Called by USP/DSP/EP CXL devices to build the VCS structures.
void cxl_vcs_register_usp(CXLVCSSwitch *sw, CXLUpstreamPort *usp, Error **errp);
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

#endif /* CXL_VCS_SWITCH_H */
