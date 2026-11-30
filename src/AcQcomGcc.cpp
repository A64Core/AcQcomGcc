/*
 * Copyright (c) 2026, A64Core Contributors. All rights reserved.
 * Based on Linux drivers/clk/qcom/gcc-sc8280xp.c:
 *   Copyright (c) 2018, 2020, The Linux Foundation. All rights reserved.
 *   Copyright (c) 2024, Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>

static constexpr uint32_t kGdscSwCollapse = (1u << 0);
static constexpr uint32_t kGdscPwrOn      = (1u << 31);
static constexpr uint32_t kCbcrClkEnable  = (1u << 0);
static constexpr uint32_t kCbcrHwCtl      = (1u << 1);
static constexpr uint32_t kCbcrClkOff     = (1u << 31);
static constexpr uint32_t kRcgCmdUpdate   = (1u << 0);
static constexpr uint32_t kRcgCmdRootOff  = (1u << 31);

struct VotedClock {
  uint32_t enableReg;
  uint32_t enableMask;
  uint32_t haltReg;
};

// SC8280XP GCC voted clocks for QUPv3 Wrap 1 + SE7 (i2c15 @ 0x00a9c000)
static const VotedClock kQup1Se7Clocks[] = {
  {0x00052008u, (1u << 20), 0x00018004u}, // gcc_qupv3_wrap_1_m_ahb_clk
  {0x00052008u, (1u << 21), 0x00018008u}, // gcc_qupv3_wrap_1_s_ahb_clk
  {0x00052008u, (1u << 19), 0x0001800Cu}, // gcc_qupv3_wrap1_core_clk
  {0x00052008u, (1u << 18), 0x00018014u}, // gcc_qupv3_wrap1_core_2x_clk
  {0x00052018u, (1u << 28), 0x00018994u}, // gcc_qupv3_wrap1_s7_clk
};

static constexpr uint32_t kQup1Se7CmdRcgr = 0x00018998u;
static constexpr uint32_t kQup1Se7CfgRcgr = 0x0001899Cu;

static constexpr uint32_t kAhb2Phy0Cbcr   = 0x0006A004u;
static constexpr uint32_t kAhb2Phy2Cbcr   = 0x0006A008u;
static constexpr uint32_t kUsb0AuxCbcr    = 0x0000F054u;
static constexpr uint32_t kUsb0ComAuxCbcr = 0x0000F058u;
static constexpr uint32_t kUsb0PipeCbcr   = 0x0000F05Cu;
static constexpr uint32_t kUsb0PipeMux    = 0x0000F060u;
static constexpr uint32_t kUsb0Usb34Mux   = 0x0000F064u; // gcc_usb34_prim_phy_pipe_clk_src
static constexpr uint32_t kUsb0RefClkCbcr = 0x0008C02Cu; // gcc_usb4_eud_clkref_clk
static constexpr uint32_t kUsb1AuxCbcr    = 0x00010054u;
static constexpr uint32_t kUsb1ComAuxCbcr = 0x00010058u;
static constexpr uint32_t kUsb1PipeCbcr   = 0x0001005Cu;
static constexpr uint32_t kUsb1PipeMux    = 0x00010060u;
static constexpr uint32_t kUsb1Usb34Mux   = 0x00010064u; // gcc_usb34_sec_phy_pipe_clk_src
static constexpr uint32_t kUsb1RefClkCbcr = 0x0008C010u; // gcc_usb4_clkref_clk
static constexpr uint32_t kUsb2AuxCbcr    = 0x000AB054u;
static constexpr uint32_t kUsb2ComAuxCbcr = 0x000AB058u;
static constexpr uint32_t kUsb2Pipe0Cbcr  = 0x000AB05Cu;
static constexpr uint32_t kUsb2Pipe0Mux   = 0x000AB060u; // gcc_usb3_mp_phy_pipe_0_clk_src
static constexpr uint32_t kUsb2Pipe1Cbcr  = 0x000AB064u;
static constexpr uint32_t kUsb2Pipe1Mux   = 0x000AB068u; // gcc_usb3_mp_phy_pipe_1_clk_src
static constexpr uint32_t kUsb2Mp0RefCbcr = 0x0008C03Cu; // gcc_usb3_mp0_clkref_clk
static constexpr uint32_t kUsb2Mp1RefCbcr = 0x0008C040u; // gcc_usb3_mp1_clkref_clk
static constexpr uint32_t kUsb2Hs0RefCbcr = 0x0008C044u; // gcc_usb2_hs0_clkref_clk
static constexpr uint32_t kUsb2Hs1RefCbcr = 0x0008C048u; // gcc_usb2_hs1_clkref_clk
static constexpr uint32_t kUsb2Hs2RefCbcr = 0x0008C04Cu; // gcc_usb2_hs2_clkref_clk
static constexpr uint32_t kUsb2Hs3RefCbcr = 0x0008C050u; // gcc_usb2_hs3_clkref_clk

// SC8280XP GCC clocks feeding GPUCC, GPU SMMU, GMU, and MDSS0
static constexpr uint32_t kGpuGpll0VoteReg  = 0x00052000u;
static constexpr uint32_t kGpuGpll0Bit      = (1u << 15); // gcc_gpu_gpll0_clk_src
static constexpr uint32_t kGpuGpll0DivBit   = (1u << 16); // gcc_gpu_gpll0_div_clk_src
static constexpr uint32_t kGpuCfgAhbCbcr    = 0x00071004u;
static constexpr uint32_t kGpuMemnocGfxCbcr = 0x00071010u;
static constexpr uint32_t kGpuSnocDvmCbcr   = 0x00071020u;
static constexpr uint32_t kDdrssGpuAxiCbcr  = 0x0007115Cu;
static constexpr uint32_t kDispHfAxiCbcr    = 0x00027010u;
static constexpr uint32_t kDispSfAxiCbcr    = 0x00027018u;

struct UsbClockGroup {
  uint32_t gdscReg;
  uint32_t cbcrCount;
  uint32_t cbcrs[14];
};

static const UsbClockGroup kUsbGroups[3] = {
  // Index 0: usb_0 (Primary USB-C)
  {
    0x0000F004u,
    11u,
    {
      0x0005D000u, // gcc_sys_noc_usb_axi_clk
      0x0005D01Cu, // gcc_aggre_usb_noc_south_axi_clk
      0x0005D020u, // gcc_aggre_usb_noc_north_axi_clk
      0x0005D024u, // gcc_aggre_usb_noc_axi_clk
      0x0000F080u, // gcc_aggre_usb3_prim_axi_clk
      0x0000F084u, // gcc_cfg_noc_usb3_prim_axi_clk
      0x0000F010u, // gcc_usb30_prim_master_clk
      0x0000F018u, // gcc_usb30_prim_sleep_clk
      0x0000F01Cu, // gcc_usb30_prim_mock_utmi_clk
      0x0000F054u, // gcc_usb3_prim_phy_aux_clk
      0x0000F058u, // gcc_usb3_prim_phy_com_aux_clk
    },
  },
  // Index 1: usb_1 (Secondary USB-C)
  {
    0x00010004u,
    11u,
    {
      0x0005D000u,
      0x0005D01Cu,
      0x0005D020u,
      0x0005D024u,
      0x00010080u, // gcc_aggre_usb3_sec_axi_clk
      0x00010084u, // gcc_cfg_noc_usb3_sec_axi_clk
      0x00010010u, // gcc_usb30_sec_master_clk
      0x00010018u, // gcc_usb30_sec_sleep_clk
      0x0001001Cu, // gcc_usb30_sec_mock_utmi_clk
      0x00010054u, // gcc_usb3_sec_phy_aux_clk
      0x00010058u, // gcc_usb3_sec_phy_com_aux_clk
    },
  },
  // Index 2: usb_2 (Multi-port controller)
  {
    0x000AB004u,
    14u,
    {
      0x0005D000u,
      0x0005D01Cu,
      0x0005D020u,
      0x0005D024u,
      0x000AB084u, // gcc_aggre_usb3_mp_axi_clk
      0x000AB088u, // gcc_cfg_noc_usb3_mp_axi_clk
      0x000AB010u, // gcc_usb30_mp_master_clk
      0x000AB018u, // gcc_usb30_mp_sleep_clk
      0x000AB01Cu, // gcc_usb30_mp_mock_utmi_clk
      0x000AB054u, // gcc_usb3_mp_phy_aux_clk
      0x000AB058u, // gcc_usb3_mp_phy_com_aux_clk
      0x0008C044u, // gcc_usb2_hs0_clkref_clk
      0x0008C048u, // gcc_usb2_hs1_clkref_clk
      0x0008C04Cu, // gcc_usb2_hs2_clkref_clk
    },
  },
};

class AcQcomGcc : public IOService {
OSDeclareDefaultStructors (AcQcomGcc)

  public : virtual bool start (IOService *provider) override;
  virtual void     stop (IOService *provider) override;
  virtual void     free () override;
  virtual IOReturn callPlatformFunction (const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                         void *param3, void *param4) override;

private:
  IOMemoryMap      *mMap           = nullptr;
  volatile uint8_t *mBase          = nullptr;
  IOLock           *mLock          = nullptr;
  const OSSymbol   *mEnableSym     = nullptr;
  const OSSymbol   *mEnableQupSym  = nullptr;
  const OSSymbol   *mEnablePhySym  = nullptr;
  const OSSymbol   *mSetPipeClkSym = nullptr;
  const OSSymbol   *mSetResetSym   = nullptr;
  const OSSymbol   *mEnableGpuSym  = nullptr;
  const OSSymbol   *mEnableDispSym = nullptr;

  uint32_t rd32 (uint32_t off) const
  {
    return *(volatile uint32_t *)(mBase + off);
  }
  void wr32 (uint32_t off, uint32_t val)
  {
    *(volatile uint32_t *)(mBase + off) = val;
  }

  bool     enableGdsc (uint32_t reg);
  bool     enableCbcr (uint32_t reg);
  bool     enableCbcrDelay (uint32_t reg);
  void     setCbcrDelay (uint32_t reg, bool enable);
  bool     enableVotedBranch (const VotedClock &clk);
  bool     ensureRcgRunning19p2 (uint32_t cmdReg, uint32_t cfgReg);
  IOReturn enableUsbController (uint32_t index);
  IOReturn enableQupSe (uint32_t wrapIndex, uint32_t seIndex);
  IOReturn enableUsbPhyClks (uint32_t usbIndex);
  IOReturn setUsbPipeClk (uint32_t usbIndex, uint32_t enableFlag);
  IOReturn setReset (uint32_t bcrReg, uint32_t assertFlag);
  IOReturn enableGpuClks ();
  IOReturn enableDispClks ();
};

OSDefineMetaClassAndStructors (AcQcomGcc, IOService)

  bool AcQcomGcc::enableGdsc (uint32_t reg)
{
  uint32_t v = rd32 (reg);
  if ((v & kGdscPwrOn) != 0u) {
    return true;
  }

  wr32 (reg, v & ~kGdscSwCollapse);
  __asm__ volatile ("dsb sy" ::: "memory");

  for (uint32_t i = 0; i < 10000; i++) {
    if ((rd32 (reg) & kGdscPwrOn) != 0u) {
      return true;
    }
    IODelay (10);
  }

  IOLog ("AcQcomGcc: GDSC 0x%x timeout (val=0x%08x)\n", reg, rd32 (reg));
  return false;
}

bool
AcQcomGcc::enableCbcr (uint32_t reg)
{
  uint32_t v = rd32 (reg);
  if (((v & kCbcrClkEnable) != 0u) && (((v & kCbcrClkOff) == 0u) || ((v & kCbcrHwCtl) != 0u))) {
    return true;
  }

  wr32 (reg, v | kCbcrClkEnable);
  __asm__ volatile ("dsb sy" ::: "memory");

  if ((rd32 (reg) & kCbcrHwCtl) != 0u) {
    IODelay (10);
    return true;
  }

  for (uint32_t i = 0; i < 5000; i++) {
    if ((rd32 (reg) & kCbcrClkOff) == 0u) {
      return true;
    }
    IODelay (5);
  }

  IOLog ("AcQcomGcc: CBCR 0x%x still off (val=0x%08x)\n", reg, rd32 (reg));
  return false;
}

bool
AcQcomGcc::enableCbcrDelay (uint32_t reg)
{
  setCbcrDelay (reg, true);
  return true;
}

void
AcQcomGcc::setCbcrDelay (uint32_t reg, bool enable)
{
  uint32_t v = rd32 (reg);
  if (enable) {
    if ((v & kCbcrClkEnable) == 0u) {
      wr32 (reg, v | kCbcrClkEnable);
      __asm__ volatile ("dsb sy" ::: "memory");
      IODelay (10);
    }
  } else {
    if ((v & kCbcrClkEnable) != 0u) {
      wr32 (reg, v & ~kCbcrClkEnable);
      __asm__ volatile ("dsb sy" ::: "memory");
      IODelay (10);
    }
  }
}

bool
AcQcomGcc::enableVotedBranch (const VotedClock &clk)
{
  uint32_t ev = rd32 (clk.enableReg);
  if ((ev & clk.enableMask) == 0u) {
    wr32 (clk.enableReg, ev | clk.enableMask);
    __asm__ volatile ("dsb sy" ::: "memory");
  }

  // Hardware-gated branches (HW_CTL=1, e.g. gcc_qupv3_wrap_1_s_ahb_clk) keep CLK_OFF=1 while idle.
  if ((rd32 (clk.haltReg) & kCbcrHwCtl) != 0u) {
    IODelay (10);
    return true;
  }

  for (uint32_t i = 0; i < 5000; i++) {
    if ((rd32 (clk.haltReg) & kCbcrClkOff) == 0u) {
      return true;
    }
    IODelay (5);
  }

  IOLog ("AcQcomGcc: voted clk 0x%x(mask=0x%x) halt 0x%x still off (val=0x%08x)\n", clk.enableReg, clk.enableMask,
         clk.haltReg, rd32 (clk.haltReg));
  return false;
}

bool
AcQcomGcc::ensureRcgRunning19p2 (uint32_t cmdReg, uint32_t cfgReg)
{
  uint32_t cmd = rd32 (cmdReg);
  uint32_t cfg = rd32 (cfgReg);
  if ((cmd & kRcgCmdRootOff) == 0u) {
    IOLog ("AcQcomGcc: RCG 0x%x already active (cmd=0x%08x cfg=0x%08x)\n", cmdReg, cmd, cfg);
    return true;
  }

  // Select BI_TCXO (parent_map_0 idx 0, 19.2 MHz) with hid_div=1 (2*1-1 = 1)
  wr32 (cfgReg, 0x00000001u);
  __asm__ volatile ("dsb sy" ::: "memory");
  wr32 (cmdReg, cmd | kRcgCmdUpdate);
  __asm__ volatile ("dsb sy" ::: "memory");

  for (uint32_t i = 0; i < 5000; i++) {
    if ((rd32 (cmdReg) & kRcgCmdUpdate) == 0u) {
      IOLog ("AcQcomGcc: RCG 0x%x configured 19.2MHz (cmd=0x%08x cfg=0x%08x)\n", cmdReg, rd32 (cmdReg), rd32 (cfgReg));
      return true;
    }
    IODelay (5);
  }

  IOLog ("AcQcomGcc: RCG 0x%x update timeout (cmd=0x%08x cfg=0x%08x)\n", cmdReg, rd32 (cmdReg), rd32 (cfgReg));
  return false;
}

IOReturn
AcQcomGcc::enableQupSe (uint32_t wrapIndex, uint32_t seIndex)
{
  if (mBase == nullptr) {
    return kIOReturnNotReady;
  }

  if ((wrapIndex != 1u) || (seIndex != 7u)) {
    IOLog ("AcQcomGcc: unsupported QUP wrap=%u se=%u\n", wrapIndex, seIndex);
    return kIOReturnUnsupported;
  }

  IOLockLock (mLock);
  (void)ensureRcgRunning19p2 (kQup1Se7CmdRcgr, kQup1Se7CfgRcgr);
  uint32_t total   = (uint32_t)(sizeof (kQup1Se7Clocks) / sizeof (kQup1Se7Clocks[0]));
  uint32_t okCount = 0;
  for (uint32_t i = 0; i < total; i++) {
    if (enableVotedBranch (kQup1Se7Clocks[i])) {
      okCount++;
    }
  }
  IOLockUnlock (mLock);

  IOLog ("AcQcomGcc: qup%u_se%u clocks=%u/%u\n", wrapIndex, seIndex, okCount, total);
  return (okCount == total) ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn
AcQcomGcc::enableUsbPhyClks (uint32_t usbIndex)
{
  if ((mBase == nullptr) || (usbIndex >= 3u)) {
    return kIOReturnBadArgument;
  }

  IOLockLock (mLock);
  bool     ahb0    = enableCbcr (kAhb2Phy0Cbcr);
  bool     ahb2    = enableCbcr (kAhb2Phy2Cbcr);
  bool     refOk   = true;
  uint32_t mux0Val = 0;
  uint32_t mux1Val = 0;
  uint32_t pipeVal = 0;
  if (usbIndex == 0u) {
    (void)enableCbcr (kUsb0AuxCbcr);
    (void)enableCbcr (kUsb0ComAuxCbcr);
    refOk = enableCbcr (kUsb0RefClkCbcr);
    // Select PHY pipe clock on both muxes:
    //   0x0F060[1:0] = 0 (USB3_PHY_WRAPPER_GCC_USB30_PIPE_CLK)
    //   0x0F064[1:0] = 0 (GCC_USB3_PRIM_PHY_PIPE_CLK_SRC, not USB4 router)
    uint32_t m0 = rd32 (kUsb0PipeMux);
    if ((m0 & 0x3u) != 0u) {
      wr32 (kUsb0PipeMux, m0 & ~0x3u);
    }
    uint32_t m1 = rd32 (kUsb0Usb34Mux);
    if ((m1 & 0x3u) != 0u) {
      wr32 (kUsb0Usb34Mux, m1 & ~0x3u);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)enableCbcrDelay (kUsb0PipeCbcr);
    mux0Val = rd32 (kUsb0PipeMux);
    mux1Val = rd32 (kUsb0Usb34Mux);
    pipeVal = rd32 (kUsb0PipeCbcr);
  } else if (usbIndex == 1u) {
    (void)enableCbcr (kUsb1AuxCbcr);
    (void)enableCbcr (kUsb1ComAuxCbcr);
    refOk       = enableCbcr (kUsb1RefClkCbcr);
    uint32_t m0 = rd32 (kUsb1PipeMux);
    if ((m0 & 0x3u) != 0u) {
      wr32 (kUsb1PipeMux, m0 & ~0x3u);
    }
    uint32_t m1 = rd32 (kUsb1Usb34Mux);
    if ((m1 & 0x3u) != 0u) {
      wr32 (kUsb1Usb34Mux, m1 & ~0x3u);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)enableCbcrDelay (kUsb1PipeCbcr);
    mux0Val = rd32 (kUsb1PipeMux);
    mux1Val = rd32 (kUsb1Usb34Mux);
    pipeVal = rd32 (kUsb1PipeCbcr);
  } else {
    (void)enableCbcr (kUsb2AuxCbcr);
    (void)enableCbcr (kUsb2ComAuxCbcr);
    bool r0     = enableCbcr (kUsb2Hs0RefCbcr);
    bool r1     = enableCbcr (kUsb2Hs1RefCbcr);
    bool r2     = enableCbcr (kUsb2Hs2RefCbcr);
    bool r3     = enableCbcr (kUsb2Hs3RefCbcr);
    bool s0     = enableCbcr (kUsb2Mp0RefCbcr);
    bool s1     = enableCbcr (kUsb2Mp1RefCbcr);
    refOk       = r0 && r1 && r2 && r3 && s0 && s1;
    uint32_t m0 = rd32 (kUsb2Pipe0Mux);
    if ((m0 & 0x3u) != 0u) {
      wr32 (kUsb2Pipe0Mux, m0 & ~0x3u);
    }
    uint32_t m1 = rd32 (kUsb2Pipe1Mux);
    if ((m1 & 0x3u) != 0u) {
      wr32 (kUsb2Pipe1Mux, m1 & ~0x3u);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)enableCbcrDelay (kUsb2Pipe0Cbcr);
    (void)enableCbcrDelay (kUsb2Pipe1Cbcr);
    mux0Val = rd32 (kUsb2Pipe0Mux);
    mux1Val = rd32 (kUsb2Pipe1Mux);
    pipeVal = rd32 (kUsb2Pipe0Cbcr);
  }
  IOLockUnlock (mLock);

  IOLog ("AcQcomGcc: usb_%u phy clks ahb2phy=[%u,%u] ref=%u mux=[0x%x,0x%x] pipe=0x%x\n", usbIndex, ahb0 ? 1u : 0u,
         ahb2 ? 1u : 0u, refOk ? 1u : 0u, mux0Val, mux1Val, pipeVal);
  return (ahb0 && ahb2 && refOk) ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn
AcQcomGcc::setUsbPipeClk (uint32_t usbIndex, uint32_t enableFlag)
{
  if ((mBase == nullptr) || (usbIndex >= 3u)) {
    return kIOReturnBadArgument;
  }

  bool en = (enableFlag != 0u);
  IOLockLock (mLock);
  if (usbIndex == 0u) {
    setCbcrDelay (kUsb0PipeCbcr, en);
  } else if (usbIndex == 1u) {
    setCbcrDelay (kUsb1PipeCbcr, en);
  } else {
    setCbcrDelay (kUsb2Pipe0Cbcr, en);
    setCbcrDelay (kUsb2Pipe1Cbcr, en);
  }
  IOLockUnlock (mLock);
  return kIOReturnSuccess;
}

IOReturn
AcQcomGcc::setReset (uint32_t bcrReg, uint32_t assertFlag)
{
  if (mBase == nullptr) {
    return kIOReturnNotReady;
  }

  bool allowed = (bcrReg == 0x0000F000u) || (bcrReg == 0x00010000u) || (bcrReg == 0x000AB000u) ||
                 (bcrReg == 0x0006A000u) || (bcrReg == 0x0004A000u) || (bcrReg == 0x0004A008u) ||
                 (bcrReg == 0x000B9018u) || (bcrReg == 0x000B9020u) ||
                 ((bcrReg >= 0x00012000u) && (bcrReg <= 0x00012014u) && ((bcrReg & 3u) == 0u)) ||
                 ((bcrReg >= 0x00050000u) && (bcrReg <= 0x0005002Cu) && ((bcrReg & 3u) == 0u));
  if (!allowed) {
    IOLog ("AcQcomGcc: rejected non-whitelisted BCR 0x%x\n", bcrReg);
    return kIOReturnBadArgument;
  }

  IOLockLock (mLock);
  uint32_t v = rd32 (bcrReg);
  if (assertFlag != 0u) {
    wr32 (bcrReg, v | 1u);
  } else {
    wr32 (bcrReg, v & ~1u);
  }
  __asm__ volatile ("dsb sy" ::: "memory");
  IODelay (20);
  IOLockUnlock (mLock);

  return kIOReturnSuccess;
}

IOReturn
AcQcomGcc::enableUsbController (uint32_t index)
{
  if ((mBase == nullptr) || (index >= 3u)) {
    return kIOReturnBadArgument;
  }

  IOLockLock (mLock);
  const UsbClockGroup &grp     = kUsbGroups[index];
  bool                 gdscOk  = enableGdsc (grp.gdscReg);
  uint32_t             okCount = 0;
  for (uint32_t i = 0; i < grp.cbcrCount; i++) {
    if (enableCbcr (grp.cbcrs[i])) {
      okCount++;
    }
  }
  IOLockUnlock (mLock);

  IOLog ("AcQcomGcc: usb_%u gdsc=%s clocks=%u/%u\n", index, gdscOk ? "ON" : "TIMEOUT", okCount, grp.cbcrCount);
  return gdscOk ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn
AcQcomGcc::enableGpuClks ()
{
  if (mBase == nullptr) {
    return kIOReturnNotReady;
  }

  IOLockLock (mLock);
  uint32_t v = rd32 (kGpuGpll0VoteReg);
  wr32 (kGpuGpll0VoteReg, v | kGpuGpll0Bit | kGpuGpll0DivBit);
  __asm__ volatile ("dsb sy" ::: "memory");
  IODelay (10);

  // Enable GCC GPU CFG AHB + AON/HWCG GPU interconnect branches without blocking
  // on CLK_OFF before GPUCC CX GDSC is powered on.
  bool cfgOk    = enableCbcrDelay (kGpuCfgAhbCbcr);
  bool memnocOk = enableCbcrDelay (kGpuMemnocGfxCbcr);
  bool snocOk   = enableCbcrDelay (kGpuSnocDvmCbcr);
  bool axiOk    = enableCbcrDelay (kDdrssGpuAxiCbcr);
  IOLockUnlock (mLock);

  IOLog ("AcQcomGcc: gpu clks gpll0=0x%08x cfg=0x%08x memnoc=0x%08x snoc=0x%08x axi=0x%08x\n", rd32 (kGpuGpll0VoteReg),
         rd32 (kGpuCfgAhbCbcr), rd32 (kGpuMemnocGfxCbcr), rd32 (kGpuSnocDvmCbcr), rd32 (kDdrssGpuAxiCbcr));
  return (cfgOk && memnocOk && snocOk && axiOk) ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn
AcQcomGcc::enableDispClks ()
{
  if (mBase == nullptr) {
    return kIOReturnNotReady;
  }

  IOLockLock (mLock);
  bool hfOk = enableCbcrDelay (kDispHfAxiCbcr);
  bool sfOk = enableCbcrDelay (kDispSfAxiCbcr);
  IOLockUnlock (mLock);

  IOLog ("AcQcomGcc: disp clks hf=%u(0x%08x) sf=%u(0x%08x)\n", hfOk ? 1u : 0u, rd32 (kDispHfAxiCbcr), sfOk ? 1u : 0u,
         rd32 (kDispSfAxiCbcr));
  return (hfOk && sfOk) ? kIOReturnSuccess : kIOReturnTimeout;
}

bool
AcQcomGcc::start (IOService *provider)
{
  if (!IOService::start (provider)) {
    return false;
  }

  mLock          = IOLockAlloc ();
  mEnableSym     = OSSymbol::withCString ("AcGccEnableUsb");
  mEnableQupSym  = OSSymbol::withCString ("AcGccEnableQup");
  mEnablePhySym  = OSSymbol::withCString ("AcGccEnableUsbPhy");
  mSetPipeClkSym = OSSymbol::withCString ("AcGccSetPipeClk");
  mSetResetSym   = OSSymbol::withCString ("AcGccSetReset");
  mEnableGpuSym  = OSSymbol::withCString ("AcGccEnableGpu");
  mEnableDispSym = OSSymbol::withCString ("AcGccEnableDisp");
  if ((mLock == nullptr) || (mEnableSym == nullptr) || (mEnableQupSym == nullptr) || (mEnablePhySym == nullptr) ||
      (mSetPipeClkSym == nullptr) || (mSetResetSym == nullptr) || (mEnableGpuSym == nullptr) ||
      (mEnableDispSym == nullptr)) {
    return false;
  }

  mMap = provider->mapDeviceMemoryWithIndex (0);
  if (mMap == nullptr) {
    IOLog ("AcQcomGcc: failed to map GCC MMIO\n");
    return false;
  }

  mBase = (volatile uint8_t *)mMap->getVirtualAddress ();
  IOLog ("AcQcomGcc: mapped GCC MMIO (len=0x%llx)\n", (unsigned long long)mMap->getLength ());

  registerService ();
  return true;
}

IOReturn
AcQcomGcc::callPlatformFunction (const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                 void *param3, void *param4)
{
  if (functionName != nullptr) {
    if (functionName == mEnableSym) {
      return enableUsbController ((uint32_t)(uintptr_t)param1);
    }
    if (functionName == mEnableQupSym) {
      return enableQupSe ((uint32_t)(uintptr_t)param1, (uint32_t)(uintptr_t)param2);
    }
    if (functionName == mEnablePhySym) {
      return enableUsbPhyClks ((uint32_t)(uintptr_t)param1);
    }
    if (functionName == mSetPipeClkSym) {
      return setUsbPipeClk ((uint32_t)(uintptr_t)param1, (uint32_t)(uintptr_t)param2);
    }
    if (functionName == mSetResetSym) {
      return setReset ((uint32_t)(uintptr_t)param1, (uint32_t)(uintptr_t)param2);
    }
    if (functionName == mEnableGpuSym) {
      return enableGpuClks ();
    }
    if (functionName == mEnableDispSym) {
      return enableDispClks ();
    }
  }

  return IOService::callPlatformFunction (functionName, waitForFunction, param1, param2, param3, param4);
}

void
AcQcomGcc::stop (IOService *provider)
{
  IOService::stop (provider);
}

void
AcQcomGcc::free ()
{
  if (mMap != nullptr) {
    mMap->release ();
    mMap = nullptr;
  }

  if (mEnableSym != nullptr) {
    mEnableSym->release ();
    mEnableSym = nullptr;
  }
  if (mEnableQupSym != nullptr) {
    mEnableQupSym->release ();
    mEnableQupSym = nullptr;
  }
  if (mEnablePhySym != nullptr) {
    mEnablePhySym->release ();
    mEnablePhySym = nullptr;
  }
  if (mSetPipeClkSym != nullptr) {
    mSetPipeClkSym->release ();
    mSetPipeClkSym = nullptr;
  }
  if (mSetResetSym != nullptr) {
    mSetResetSym->release ();
    mSetResetSym = nullptr;
  }
  if (mEnableGpuSym != nullptr) {
    mEnableGpuSym->release ();
    mEnableGpuSym = nullptr;
  }
  if (mEnableDispSym != nullptr) {
    mEnableDispSym->release ();
    mEnableDispSym = nullptr;
  }

  if (mLock != nullptr) {
    IOLockFree (mLock);
    mLock = nullptr;
  }

  IOService::free ();
}
