/*
 * CXL VCS Capable Switch Object
 *
 * Copyright(C) 2026 University of Manchester.
 * Author: Joshua Lant <joshualant@gmail.com>.
 *
 * This work is licensed under the terms of the GNU GPL, version 2. See the
 * COPYING file in the top-level directory.
 *
 * SPDX-License-Identifier: GPL-v2-only
 */
#include "hw/cxl/cxl_vcs_switch.h"
#include "qobject/qdict.h"
#include "monitor/qdev.h"

/* Primary FM here is used when the FM is local to the QEMU instance. Setting
 * local-fm=false in cli results in instantiation of remote listener for FM
 * commands (TODO: to be implemented) */
static bool cxl_vcs_get_local_fm(Object *obj, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    return vcs->local_fm;
}
static void cxl_vcs_set_local_fm(Object *obj, bool value, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    vcs->local_fm = value;
}

/* Binds an already realized MLD to a VPPB in the switch */
static CXLRetCode cxl_vcs_bind_realized_vppb(CXLVCSSwitch *sw, uint8_t vcs_id,
        uint8_t vppb_id, uint8_t dsp_ppb_id, uint8_t ld_id)
{
    /* TODO: Implement... Required for handling MLD devices... */
    return CXL_MBOX_UNSUPPORTED;
}

/* Binds a hidden device (simple SLD) to a VPPB in the switch */
static CXLRetCode cxl_vcs_bind_qdict_vppb(CXLVCSSwitch *sw, uint8_t vcs_id,
        uint8_t vppb_id, uint8_t dsp_ppb_id, uint8_t ld_id)
{
    Error *local_err = NULL;
    CXLVPPBInfo *vppb;
    CXLDownstreamPPB *dspppb;
    QDict *bind_opts;
    DeviceState *dev;

    // Upstream to bind
    if(!sw->usp_ppbs[vcs_id]) {
        return CXL_MBOX_INVALID_INPUT;
    }
    vppb = sw->usp_ppbs[vcs_id]->info->vppbs[vppb_id];
    if(!vppb) {
        return CXL_MBOX_INVALID_INPUT;
    }
    PCIDevice *vppb_dev = PCI_DEVICE(vppb->dsp);

    //Downstream to bind
    dspppb = sw->dsp_ppbs[dsp_ppb_id];
    if(!dspppb) {
        return CXL_MBOX_INVALID_INPUT;
    }

    // Get DSP bus id from qdev
    bind_opts = qdict_clone_shallow(dspppb->opts);
    qdict_put_str(bind_opts, "bus", vppb_dev->qdev.id);
    qdict_del(bind_opts, "vcs");
    qdict_del(bind_opts, "dsppb");

    uint8_t prev_binding_status = vppb->binding_status;
    vppb->binding_status = CXL_VPPB_BINDING_STATUS_IN_PROGRESS;
    dev = qdev_device_add_from_qdict(bind_opts, dspppb->from_json, &local_err);
    if(!dev || local_err) {
        vppb->binding_status = prev_binding_status;
        return CXL_MBOX_INTERNAL_ERROR;
    }

    vppb->bound_port_id = dsp_ppb_id;
    vppb->bound_ld_id = CXL_INVALID_BOUND_LD_ID; // TODO: support MLDs.
    vppb->binding_status = CXL_VPPB_BINDING_STATUS_BOUND_PORT;
    dspppb->dev = dev;
    dspppb->is_bound = true;
    dspppb->bound_vcs_id = vcs_id;
    dspppb->bound_vppb_id = vppb_id;
    qobject_unref(bind_opts);

    return CXL_MBOX_SUCCESS;
}

CXLRetCode cxl_vcs_bind_vppb(CXLVCSSwitch *sw, uint8_t vcs_id, uint8_t vppb_id,
        uint8_t dsp_ppb_id, uint16_t ld_id)
{
    if(cxl_vcs_get_local_fm(OBJECT(sw), NULL)) {
        if(ld_id == CXL_UNSUPPORTED_LD_ID) {
            return cxl_vcs_bind_qdict_vppb(sw, vcs_id, vppb_id,
                    dsp_ppb_id, ld_id);
        } else {
            // TODO: Connect up already realized device
            // (needed for MLD support).
            return cxl_vcs_bind_realized_vppb(sw, vcs_id, vppb_id,
                    dsp_ppb_id, ld_id);
        }
    }
    else {
        // TODO: Send bind command to remote QEMU process...
        return CXL_MBOX_UNSUPPORTED;
    }
}

static CXLRetCode cxl_vcs_unbind_qdict_vppb(CXLVCSSwitch *sw, uint8_t vcs_id,
                                       uint8_t vppb_id, uint8_t options)
{
    Error *local_err = NULL;
    CXLVPPBInfo *vppb_info;
    CXLDownstreamPPB *dspppb = NULL;

    if(!sw->usp_ppbs[vcs_id]) {
        return CXL_MBOX_INVALID_INPUT;
    }

    vppb_info = sw->usp_ppbs[vcs_id]->info->vppbs[vppb_id];
    if (!vppb_info ||
        (vppb_info->binding_status == CXL_VPPB_BINDING_STATUS_UNBOUND) ||
        (vppb_info->binding_status == CXL_VPPB_BINDING_STATUS_IN_PROGRESS)) {
        return CXL_MBOX_INVALID_INPUT;
    }

    for (int i = 0; i < sw->num_dsp_ppbs; i++) {
        if (sw->dsp_ppbs[i] &&
                sw->dsp_ppbs[i]->is_bound &&
                sw->dsp_ppbs[i]->bound_vcs_id == vcs_id &&
                sw->dsp_ppbs[i]->bound_vppb_id == vppb_id) {
            dspppb = sw->dsp_ppbs[i];
            break;
        }
    }

    if (!dspppb) {
        return CXL_MBOX_INVALID_INPUT;
    }

    if (!dspppb->dev) {
        return CXL_MBOX_INVALID_INPUT;
    }

    /* Options from cxl v3.2 (Table 7-34), Bits[3:0].
      — 0h = Wait for port Link Down before unbinding
      — 1h = Simulate Managed Hot-Remove
      — 2h = Simulate Surprise Hot-Remove */
    options = options & 0x0F;
    if (options == CXL_VPPB_UNBIND_WAIT_FOR_LINK_DOWN) {
        // TODO: implement
        return CXL_MBOX_INVALID_INPUT;
    }
    else if(options == CXL_VPPB_UNBIND_MANAGED_HOT_REMOVE) {
        // unrealize listener will fire once guest notifies the port...
        qdev_unplug(dspppb->dev, &local_err);
        vppb_info->binding_status = CXL_VPPB_BINDING_STATUS_IN_PROGRESS;
        if (local_err) {
            return CXL_MBOX_INTERNAL_ERROR;
        }
        return CXL_MBOX_SUCCESS;
    }
    else if (options == CXL_VPPB_UNBIND_SURPRISE_HOT_REMOVE) {
        // TODO: implement, This isn't a true surprise removal...
        qdev_unplug(dspppb->dev, &local_err);
        if (local_err) {
            return CXL_MBOX_INTERNAL_ERROR;
        }
        object_unparent(OBJECT(dspppb->dev));
        dspppb->is_bound      = false;
        dspppb->bound_vcs_id  = 0;
        dspppb->bound_vppb_id = 0;

        /* Clear VPPB binding state so Get Virtual Switch Info reflects unbound */
        vppb_info->binding_status = CXL_VPPB_BINDING_STATUS_UNBOUND;
        vppb_info->bound_port_id  = 0;
        vppb_info->bound_ld_id    = CXL_INVALID_BOUND_LD_ID;
        dspppb->dev = NULL;
        /* TODO: Generate Virtual CXL Switch Event Record per CXL spec
         * section 7.6.6.6  */
        return CXL_MBOX_SUCCESS;
    }
    else {
        return CXL_MBOX_INVALID_INPUT;
    }

}

CXLRetCode cxl_vcs_unbind_vppb(CXLVCSSwitch *sw, uint8_t vcs_id,
        uint8_t vppb_id, uint16_t option)
{
    /*TODO: Only currently unbinding an unrealizing whole device.
     * Implement for MLD partial unbinding of single extents etc.
     * */
    return cxl_vcs_unbind_qdict_vppb(sw, vcs_id, vppb_id, option);
}

void cxl_vcs_identify_switch_device(CXLVCSSwitch *sw)
{
    //TODO: implement
}
void cxl_vcs_get_physical_port_state(CXLVCSSwitch *sw)
{
    //TODO: implement
}
void cxl_vcs_physical_port_control(CXLVCSSwitch *sw)
{
    //TODO: implement
}
void cxl_vcs_get_virtual_switch_info(CXLVCSSwitch *sw)
{
    //TODO: implement
}

void cxl_vcs_register_usp(CXLVCSSwitch *sw, CXLUpstreamPort *usp,
        Error **errp)
{
    uint8_t ppb = usp->ppb;

    if(strcmp(object_get_canonical_path_component(OBJECT(sw)), usp->vcs_name)) {
        error_setg(errp, "VCS id for USP and switch do not match...\n");
    }

    if (ppb >= sw->num_usp_ppbs) {
        error_setg(errp, "vcs '%s': ppb %u >= usp-ppbs %u",
                   object_get_canonical_path_component(OBJECT(sw)),
                   ppb, sw->num_usp_ppbs);
        return;
    }
    if (sw->usp_ppbs[ppb]) {
        error_setg(errp, "vcs '%s': USP slot %u already registered",
                   object_get_canonical_path_component(OBJECT(sw)), ppb);
        return;
    }

    sw->usp_ppbs[ppb] = g_new0(CXLUpstreamPPB, 1);
    sw->usp_ppbs[ppb]->usp = usp;
    sw->usp_ppbs[ppb]->info = g_new0(CXLVCSInfoBlock, 1);
    sw->usp_ppbs[ppb]->info->vcs_id = ppb;
    sw->usp_ppbs[ppb]->info->usp_id = ppb;
    sw->usp_ppbs[ppb]->info->num_vppbs = 0;
    sw->usp_ppbs[ppb]->info->vcs_state = CXL_VCS_STATE_ENABLED;
    usp->swcci.vcs = sw;
}

void cxl_vcs_register_vppb(CXLVCSSwitch *sw, CXLUpstreamPort *usp,
        CXLDownstreamPort *dsp, Error **errp)
{
    CXLUpstreamPPB *vcs;

    for(int i = 0; i < CXL_MAX_VCS_PORTS; i++) {
        if(sw->usp_ppbs[i]) {
            if(usp == sw->usp_ppbs[i]->usp) {
                vcs = sw->usp_ppbs[i];
                break;
            }
        } else {
            error_setg(errp, "The USP was not found in the VCS list...");
            return;
        }
    }

    for(int i = 0; i < CXL_MAX_VPPB_PER_VCS; i++) {
        if(!vcs->info->vppbs[i]) {
            // Free vppb slot.. lets allocate and populate it...
            CXLVPPBInfo *vppb = g_new0(CXLVPPBInfo, 1);
            vppb->dsp = PCI_DEVICE(dsp);
            vppb->binding_status = CXL_VPPB_BINDING_STATUS_UNBOUND;
            vcs->info->vppbs[i] = vppb;
            vcs->info->num_vppbs = vcs->info->num_vppbs + 1;
            return;
        }
    }

    error_setg(errp, "No free VPPB slots in the VCS...");
    return;
}

void cxl_vcs_register_qdict_dsppb(CXLVCSSwitch *sw, const QDict *opts,
        bool from_json, Error **errp)
{
    QDict *dev_opts;
    int ppb;
    const char *ppb_str = qdict_get_try_str(opts, "dsppb");
    ppb = atoi(ppb_str);
    if(ppb == -1) {
        error_setg(errp, "No ppb id given in cli.");
        return;
    }

    if (ppb >= sw->num_dsp_ppbs) {
        error_setg(errp, "vcs '%s': dsppb %u >= dsp-ppbs %u",
                   object_get_canonical_path_component(OBJECT(sw)),
                   ppb, sw->num_dsp_ppbs);
        return;
    }
    if (sw->dsp_ppbs[ppb]) {
        error_setg(errp, "vcs '%s': DSP PPB slot %u already occupied",
                   object_get_canonical_path_component(OBJECT(sw)), ppb);
        return;
    }

    dev_opts = qdict_clone_shallow(opts);
    qdict_del(dev_opts, "vcs");
    qdict_del(dev_opts, "dsppb");
    qdict_del(dev_opts, "bus");

    sw->dsp_ppbs[ppb] = g_new0(CXLDownstreamPPB, 1);
    sw->dsp_ppbs[ppb]->opts      = dev_opts;
    sw->dsp_ppbs[ppb]->from_json = from_json;
    sw->dsp_ppbs[ppb]->is_bound  = false;
}

void cxl_vcs_register_dsppb(CXLVCSSwitch *sw, const QDict *opts,
        bool from_json, Error **errp)
{

    DeviceState *dev = qdev_new(qdict_get_str(opts, "driver"));
    qdev_set_id(dev, g_strdup(qdict_get_try_str(opts, "id")), errp);
    int ppb;
    const char *ppb_str = qdict_get_try_str(opts, "dsppb");
    ppb = atoi(ppb_str);
    if(ppb == -1) {
        error_setg(errp, "No ppb id given in cli.");
        return;
    }

    QDict *dev_opts = qdict_clone_shallow(opts);
    qdict_del(dev_opts, "driver");
    qdict_del(dev_opts, "bus");
    qdict_del(dev_opts, "id");
    qdict_del(dev_opts, "vcs");
    qdict_del(dev_opts, "dsppb");
    object_set_properties_from_keyval(OBJECT(dev), dev_opts, from_json, errp);
    qobject_unref(dev_opts);
    // store, don't realize
    sw->dsp_ppbs[ppb]->dev = dev;
}

static bool cxl_vcs_switch_can_be_deleted(UserCreatable *uc)
{
    return false;
}

/* When a device is instantiated downstream of a VCS's PPB, we
 * store the qdicts from the CLI, to realize the device at a
 * future time.
 */
bool cxl_vcs_hide_device_listener(DeviceListener *listener, const QDict *opts,
                        bool from_json, Error **errp)
{
    CXLVCSSwitch *vcs = container_of(listener, CXLVCSSwitch, listener);
    const char *vcs_id_str   = qdict_get_try_str(opts, "vcs");
    const char *ppb_str = qdict_get_try_str(opts, "dsppb");
    int ppb;

    /* Not our device — don't claim it */
    if (!vcs_id_str || !ppb_str) {
        return false;
    }
    if(vcs_id_str) {
        if(strcmp(vcs_id_str,
                    object_get_canonical_path_component(OBJECT(vcs)))) {
            return false;
        }
    }
    if(ppb_str) {
        ppb = atoi(ppb_str);
        if(vcs->dsp_ppbs[ppb]) {
            error_setg(errp,
                "The ppb %s is already populated by another device.", ppb_str);
            return false;
        }
    }

    cxl_vcs_register_qdict_dsppb(vcs, opts, from_json, errp);

    return true;
}

/*
 * Listener is added for unbinding. When a device is unbound using the
 * Fabric Manager with 'managed' hot-remove option, a notificaiton is
 * sent to the guest, which should perform a graceful teardown and notify
 * the port of completion. At this point this listener unrealizes the device.
 */
static void cxl_vcs_ppb_unrealize_listener(DeviceListener *listener,
        DeviceState *dev)
{
    CXLVCSSwitch *sw = container_of(listener, CXLVCSSwitch, listener);
    CXLDownstreamPPB *dspppb;
    CXLVPPBInfo *vppb_info;

    for (int i = 0; i < sw->num_dsp_ppbs; i++) {
        if (sw->dsp_ppbs[i] && (sw->dsp_ppbs[i]->dev == dev)) {
            dspppb = sw->dsp_ppbs[i];
            break;
        }
    }
    if(!dspppb) {
        return;
    }

    vppb_info =
        sw->usp_ppbs[dspppb->bound_vcs_id]->info->vppbs[dspppb->bound_vppb_id];
    object_unparent(OBJECT(dspppb->dev));
    dspppb->dev = NULL;
    dspppb->is_bound      = false;
    dspppb->bound_vcs_id  = 0;
    dspppb->bound_vppb_id = 0;
    vppb_info->binding_status = CXL_VPPB_BINDING_STATUS_UNBOUND;
    vppb_info->bound_port_id  = 0;
    vppb_info->bound_ld_id    = CXL_INVALID_BOUND_LD_ID;
    /* TODO: generate Virtual CXL Switch Event Record */
}

static void cxl_vcs_switch_complete(UserCreatable *uc, Error **errp)
{
    CXLVCSSwitch *sw = CXL_VCS_SWITCH(uc);
    sw->listener.hide_device = cxl_vcs_hide_device_listener;
    sw->listener.unrealize = cxl_vcs_ppb_unrealize_listener;
    device_listener_register(&sw->listener);
}

static void vcs_get_usp_ppbs(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    uint8_t val = vcs->num_usp_ppbs;
    visit_type_uint8(v, name, &val, errp);
}

static void vcs_set_usp_ppbs(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    uint8_t val;
    if (!visit_type_uint8(v, name, &val, errp)) {
        return;
    }
    vcs->num_usp_ppbs = val;
}
static void vcs_get_dsp_ppbs(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    uint8_t val = vcs->num_dsp_ppbs;
    visit_type_uint8(v, name, &val, errp);
}

static void vcs_set_dsp_ppbs(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    CXLVCSSwitch *vcs = CXL_VCS_SWITCH(obj);
    uint8_t val;
    if (!visit_type_uint8(v, name, &val, errp)) {
        return;
    }
    vcs->num_dsp_ppbs = val;
}

static void cxl_vcs_class_init(ObjectClass *oc, const void *data)
{
    CXLVCSSwitchClass *cc = CXL_VCS_SWITCH_CLASS(oc);
    UserCreatableClass *ucc = USER_CREATABLE_CLASS(oc);
    ucc->complete = cxl_vcs_switch_complete;
    ucc->can_be_deleted = cxl_vcs_switch_can_be_deleted;
    cc->identify_switch_device = cxl_vcs_identify_switch_device;
    cc->get_physical_port_state = cxl_vcs_get_physical_port_state;
    cc->physical_port_control = cxl_vcs_physical_port_control;
    cc->get_virtual_switch_info = cxl_vcs_get_virtual_switch_info;
    cc->bind_vppb = cxl_vcs_bind_vppb;
    cc->unbind_vppb = cxl_vcs_unbind_vppb;

    object_class_property_add_bool(oc, "local-fm",
                              cxl_vcs_get_local_fm, cxl_vcs_set_local_fm);
    object_class_property_set_description(oc, "local-fm",
        "true = FM authority (mctp connected guest), \
        false = slave listener (IPC)");
    object_class_property_add(oc, "usp-ppbs", "uint8",
                          vcs_get_usp_ppbs, vcs_set_usp_ppbs,
                          NULL, NULL);
    object_class_property_set_description(oc, "usp-ppbs",
        "Number of upstream ports in the switch");
    object_class_property_add(oc, "dsp-ppbs", "uint8",
                          vcs_get_dsp_ppbs, vcs_set_dsp_ppbs,
                          NULL, NULL);
    object_class_property_set_description(oc, "dsp-ppbs",
        "Number of downstream ports in the switch");
}

static void cxl_vcs_instance_init(Object *obj)
{
    // TODO: Nothing here yet...
}

static void cxl_vcs_instance_finalize(Object *obj)
{
    // TODO: Nothing here yet...
}

static const InterfaceInfo cxl_vcs_interfaces[] = {
    { TYPE_USER_CREATABLE },
    { }
};

static const TypeInfo cxl_vcs_info = {
    .name = TYPE_CXL_VCS_SWITCH,
    .parent = TYPE_OBJECT,
    .instance_size = sizeof(CXLVCSSwitch),
    .class_size = sizeof(CXLVCSSwitchClass),
    .class_init = cxl_vcs_class_init,
    .instance_init = cxl_vcs_instance_init,
    .instance_finalize = cxl_vcs_instance_finalize,
    .interfaces = cxl_vcs_interfaces,
};

static void cxl_vcs_register(void)
{
    type_register_static(&cxl_vcs_info);
}

type_init(cxl_vcs_register)
