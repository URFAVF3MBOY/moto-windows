#!/system/bin/sh
D=/data/local/tmp/mw; M=$D/mmio; [ -c /dev/mem ] || mknod /dev/mem c 1 1
rd() { v=$($M r $1 | cut -d' ' -f2); echo "$2 $1 = $v"; }
rd 10005470 "GPIO_MODE23     "
rd 10005480 "GPIO_MODE24     "
rd 10005060 "GPIO_DIR6       "
rd 10005160 "GPIO_DOUT6      "
rd 11EC0000 "IOCFG_RT DRV0   "
rd 1C001000 "SPM POWERON_CFG "
rd 1C001E04 "SPM CONN_PWR_CON"
rd 1C007200 "RGU VLP_SWSYSRST"
rd 1C007208 "RGU VCORE_SWRST "
rd 10001C40 "INFRA PROT_EN0  "
rd 10001C4C "INFRA PROT_RDY0 "
rd 10001C50 "INFRA PROT_EN1  "
rd 10001C5C "INFRA PROT_RDY1 "
rd 10001C90 "MCU_CONN PROT_EN"
rd 10001C9C "MCU_CONN PROTRDY"
rd 10001380 "EMI MAPPING     "
rd 10001388 "EMI PERI MAPPING"
rd 10001398 "EMI GPS MAPPING "
rd 1C00D004 "SRCLKEN_RC CFG1 "
p=0x$($M r 1C001E04 | cut -d' ' -f2)
b0=0x$($M r 10001C9C | cut -d' ' -f2); b1=0x$($M r 10001C4C | cut -d' ' -f2); b2=0x$($M r 10001C5C | cut -d' ' -f2)
if [ $(( (p >> 30) & 3 )) = 3 ] && [ $(( p & 0x13 )) = 1 ] && [ $(( b0 & 3 )) = 0 ] && \
   [ $(( (b1 >> 8) & 1 )) = 0 ] && [ $(( (b2 >> 12) & 1 )) = 0 ]; then
  echo "CONNSYS powered, reading it:"
  rd 180B1010 "CONN chip id    "
  rd 180B101C "CONN config id  "
  rd 18002000 "MCU HW_VER      "
  rd 18002004 "MCU FW_VER      "
  rd 18002440 "MCU BUSHANGCR   "
  rd 18002504 "MCU BT_EMI_ENTRY"
  rd 18002508 "MCU WF_EMI_ENTRY"
  rd 18002600 "MCU COM_REG0    "
  rd 1800701C "HIF_ON CFG_RSV  "
  rd 18007104 "HIF_ON CPUPCR   "
  rd 180C1130 "CONN_ON RSV     "
  rd 180C1168 "CONN_ON EMI_SLP "
  rd 180C1200 "CONN_ON OSC_CTL "
  rd 180C1240 "CONN_ON RC_OSC0 "
else
  echo "CONNSYS off or protected (CONN_PWR_CON=$p), not reading 0x18xxxxxx"
fi
if [ "$1" = pmic ]; then
  cat /sys/kernel/debug/regulator/regulator_summary 2>/dev/null | grep -iE "vrfio18|vcn|vrfck|name"
  for g in /sys/kernel/debug/regmap/*; do
    case "$g" in *spmi*|*mt63*|*mt66*|*pmic*) echo "== $g"; cat "$g/name" 2>/dev/null; cat "$g/registers" > "$D/$(basename "$g").regs" 2>/dev/null && wc -l "$D/$(basename "$g").regs";; esac
  done
fi
