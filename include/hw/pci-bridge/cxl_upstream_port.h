
#ifndef CXL_USP_H
#define CXL_USP_H
#include "hw/pci/pcie.h"
#include "hw/pci/pcie_port.h"
#include "hw/cxl/cxl.h"
#include "hw/cxl/cxl_port.h"

typedef struct CXLUpstreamPort {
    /*< private >*/
    PCIEPort parent_obj;

    /*< public >*/
    CXLComponentState cxl_cstate;
    CXLCCI swcci;
    CXLCCI mctpcci;
    CXLPhyPortPerst perst;

    PCIExpLinkSpeed speed;
    PCIExpLinkWidth width;
    bool flitmode;

    DOECap doe_cdat;
    uint64_t sn;
    //char *vcs_name;
    //uint8_t ppb;
} CXLUpstreamPort;

#endif /* CXL_SUP_H */
