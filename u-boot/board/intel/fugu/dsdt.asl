/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * ACPI DSDT for ASUS/Google Nexus Player (fugu - Intel Atom Z3560 Moorefield)
 * Derived from upstream Intel Tangier ASL + decoded fugu SFI tables.
 */

#include <asm/acpi/statdef.asl>
#include <asm/arch/iomap.h>

DefinitionBlock("dsdt.aml", "DSDT", 2, "U-BOOT", "FUGUACPI", 0x00010000)
{
    Method(_PTS, 1)
    {
    }

    Method(_WAK, 1)
    {
        Return (Package() { Zero, Zero })
    }

    /* ACPI global NVS */
    #include <asm/arch/acpi/global_nvs.asl>

    Scope (\_SB)
    {
        /* Intel Atom Z3560 Quad-Core Processors (matching MADT LAPIC UIDs 0..3) */
        Device (CPU0)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, Zero)
            Name (_STA, STA_VISIBLE)
        }

        Device (CPU1)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, One)
            Name (_STA, STA_VISIBLE)
        }

        Device (CPU2)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0x02)
            Name (_STA, STA_VISIBLE)
        }

        Device (CPU3)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0x03)
            Name (_STA, STA_VISIBLE)
        }

        /* Real Time Clock */
        Device (RTC0)
        {
            Name (_HID, EisaId ("PNP0B00"))
            Name (_CRS, ResourceTemplate()
            {
                IO(Decode16, 0x70, 0x70, 0x01, 0x08)
            })
        }

        /* Intel Moorefield Family-Level Interface Shim (pinctrl-moorefield) */
        Device (FLIS)
        {
            Name (_HID, "INTC1003")
            Name (_DDN, "Intel Moorefield Family-Level Interface Shim")
            Name (RBUF, ResourceTemplate()
            {
                Memory32Fixed(ReadWrite, 0xFF0C0000, 0x00008000)
                PinGroup("uart0", ResourceProducer, ) { 109, 110, 111, 112 }
                PinGroup("uart1", ResourceProducer, ) { 113, 114, 115, 116 }
                PinGroup("uart2", ResourceProducer, ) { 117, 118, 119, 120 }
            })

            Method (_CRS, 0, NotSerialized)
            {
                Return (RBUF)
            }

            Name (_STA, STA_VISIBLE)
        }

        Device (PCI0)
        {
            Name (_HID, EISAID("PNP0A08"))    /* PCIe */
            Name (_CID, EISAID("PNP0A03"))    /* PCI */
            Name (_UID, Zero)
            Name (_BBN, Zero)

            Name (MCRS, ResourceTemplate()
            {
                /* Bus Numbers (bus 00-00, matching MCFG) */
                WordBusNumber(ResourceProducer, MinFixed, MaxFixed, PosDecode,
                        0x0000, 0x0000, 0x0000, 0x0000, 0x0001, , , PB00)

                /* IO Region 0 */
                WordIO(ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                        0x0000, 0x0000, 0x0cf7, 0x0000, 0x0cf8, , , PI00)

                /* PCI Config Space */
                IO(Decode16, 0x0cf8, 0x0cf8, 0x0001, 0x0008)

                /* IO Region 1 */
                WordIO(ResourceProducer, MinFixed, MaxFixed, PosDecode, EntireRange,
                        0x0000, 0x0d00, 0xffff, 0x0000, 0xf300, , , PI01)

                /* GPIO Low Memory Region (00:0c.0 BAR 1 @ 0x000ca940-0x000ca947) */
                DWordMemory(ResourceProducer, PosDecode, MinFixed, MaxFixed,
                        Cacheable, ReadWrite,
                        0x00000000, 0x000ca940, 0x000ca94f, 0x00000000,
                        0x00000010, , , GP00)

                /* SST Audio DSP Memory Region */
                DWordMemory(ResourceProducer, PosDecode, MinFixed, MaxFixed,
                        Cacheable, ReadWrite,
                        0x00000000, 0x05e00000, 0x05ffffff, 0x00000000,
                        0x00200000, , , SST0)

                /* PCI MMIO Window (0x80000000 - 0xffffffff) */
                DWordMemory(ResourceProducer, PosDecode, MinFixed, MaxFixed,
                        NonCacheable, ReadWrite,
                        0x00000000, 0x80000000, 0xffffffff, 0x00000000,
                        0x80000000, , , PMEM)
            })

            Method (_CRS, 0, Serialized)
            {
                Return (MCRS)
            }

            /* Reserve MCFG MMCONFIG space (0x3f600000) */
            Device (PDRC)
            {
                Name (_HID, EISAID("PNP0C02"))
                Name (_UID, One)
                Name (PDRS, ResourceTemplate()
                {
                    Memory32Fixed(ReadWrite, MCFG_BASE_ADDRESS, MCFG_BASE_SIZE)
                })
                Method (_CRS, 0, Serialized)
                {
                    Return (PDRS)
                }
            }

            Method (_OSC, 4)
            {
                If (LEqual(Arg0, ToUUID("33db4d5b-1ff7-401c-9657-7441c03dd766"))) {
                    Return (Arg3)
                } Else {
                    CreateDWordField(Arg3, 0, CDW1)
                    Or(CDW1, 4, CDW1)
                    Return (Arg3)
                }
            }

            /* Tangier/Moorefield GPIO controller (00:0c.0 - 8086:1199) */
            Device (GPIO)
            {
                Name (_ADR, 0x000c0000)
                Name (_STA, STA_VISIBLE)

                Name (AVBL, Zero)
                Method (_REG, 2, NotSerialized)
                {
                    If (Arg0 == 0x08)
                    {
                        AVBL = Arg1
                    }
                }

                OperationRegion (GPOP, GeneralPurposeIo, 0, 1)
                Field (GPOP, ByteAcc, NoLock, Preserve)
                {
                    Connection (
                        GpioIo(Exclusive, PullDefault, 0, 0, IoRestrictionOutputOnly,
                            "\\_SB.PCI0.GPIO", 0, ResourceConsumer, , ) { 96 }
                    ),
                    WFD3, 1,
                }
            }

            /* Broadcom BCM4354 SDIO Wi-Fi host (00:01.3 - 8086:1492) */
            Device (SDHC)
            {
                Name (_ADR, 0x00010003)
                Name (_DEP, Package (0x01) { GPIO })
                Name (PSTS, Zero)
                Name (_STA, STA_VISIBLE)

                Method (_PS3, 0, NotSerialized)
                {
                }

                Method (_PS0, 0, NotSerialized)
                {
                    If (PSTS == Zero)
                    {
                        If (^^GPIO.AVBL == One)
                        {
                            ^^GPIO.WFD3 = One
                            PSTS = One
                        }
                    }
                }

                /* BCM4354 Function 1 */
                Device (BRC1)
                {
                    Name (_ADR, 0x01)
                    Name (_DEP, Package (0x01) { GPIO })
                    Name (_STA, STA_VISIBLE)

                    Method (_RMV, 0, NotSerialized) { Return (Zero) }

                    Method (_PS3, 0, NotSerialized)
                    {
                        If (^^^GPIO.AVBL == One)
                        {
                            ^^^GPIO.WFD3 = Zero
                            PSTS = Zero
                        }
                    }

                    Method (_PS0, 0, NotSerialized)
                    {
                        If (PSTS == Zero)
                        {
                            If (^^^GPIO.AVBL == One)
                            {
                                ^^^GPIO.WFD3 = One
                                PSTS = One
                            }
                        }
                    }
                }

                /* BCM4354 Function 2 */
                Device (BRC2)
                {
                    Name (_ADR, 0x02)
                    Name (_STA, STA_VISIBLE)
                    Method (_RMV, 0, NotSerialized) { Return (Zero) }
                }
            }

            /* Synopsys DWC3 USB OTG/Gadget (00:11.0 - 8086:119e) */
            Device (DWC3)
            {
                Name (_ADR, 0x00110000)
                Name (_STA, STA_VISIBLE)

                Device (RHUB)
                {
                    Name (_ADR, Zero)
                    Device (HS01) { Name (_ADR, 1) }
                    Device (SS01) { Name (_ADR, 2) }
                }
            }

            /* High-Speed UART 0 (00:04.1 - 8086:1191 @ 0xff010080): Broadcom BCM4354 Bluetooth */
            Device (HSU0)
            {
                Name (_ADR, 0x00040001)
                Name (_STA, STA_VISIBLE)

                Device (BTH0)
                {
                    Name (_HID, "BCM2E95")
                    Name (_DEP, Package () { GPIO, HSU0 })
                    Name (_STA, STA_VISIBLE)

                    Name (RBUF, ResourceTemplate()
                    {
                        UartSerialBus(0x0001C200, DataBitsEight, StopBitsOne,
                            0xFC, LittleEndian, ParityTypeNone, FlowControlHardware,
                            0x20, 0x20, "\\_SB.PCI0.HSU0", 0, ResourceConsumer, , )
                        GpioInt(Level, ActiveHigh, Exclusive, PullNone, 0,
                            "\\_SB.PCI0.GPIO", 0, ResourceConsumer, , ) { 185 }
                        GpioIo(Exclusive, PullDefault, 0, 0, IoRestrictionOutputOnly,
                            "\\_SB.PCI0.GPIO", 0, ResourceConsumer, , ) { 184 }
                        GpioIo(Exclusive, PullDefault, 0, 0, IoRestrictionOutputOnly,
                            "\\_SB.PCI0.GPIO", 0, ResourceConsumer, , ) { 71 }
                    })

                    Method (_CRS, 0, Serialized)
                    {
                        Return (RBUF)
                    }

                    Name (_DSD, Package () {
                        ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                        Package () {
                            Package () { "host-wakeup-gpios", Package () { ^BTH0, 0, 0, 0 } },
                            Package () { "device-wakeup-gpios", Package () { ^BTH0, 1, 0, 0 } },
                            Package () { "shutdown-gpios", Package () { ^BTH0, 2, 0, 0 } },
                        }
                    })
                }
            }

            /* DesignWare I2C1 (00:08.0 - IT8566 HDMI-CEC MCU at 0x68, GPIO 55 IRQ) */
            Device (I2C1)
            {
                Name (_ADR, 0x00080000)
                Name (_DDN, "Synopsys DesignWare I2C1 (ITE IT8566 HDMI-CEC MCU)")
                Name (_STA, STA_VISIBLE)
                Name (SSCN, Package () { 0x02F8, 0x037B, Zero })
                Name (FMCN, Package () { 0x0087, 0x010A, Zero })
                Name (HSCN, Package () { 0x0008, 0x0020, Zero })

                Device (CEC0)
                {
                    Name (_HID, "ITE8566")
                    Name (_DDN, "ITE IT8566 HDMI-CEC Controller")
                    Name (_DEP, Package () { \_SB.PCI0.GPIO })
                    Name (_STA, STA_VISIBLE)
                    Name (RBUF, ResourceTemplate ()
                    {
                        I2cSerialBusV2 (0x0068, ControllerInitiated, 400000,
                            AddressingMode7Bit, "\\_SB.PCI0.I2C1",
                            0x00, ResourceConsumer, , Exclusive, )
                        GpioInt (Edge, ActiveLow, Exclusive, PullUp, 0x0000,
                            "\\_SB.PCI0.GPIO", 0x00, ResourceConsumer, , )
                            { 55 }
                    })
                    Method (_CRS, 0, Serialized)
                    {
                        Return (RBUF)
                    }
                }
            }

            /* SCU IPC (00:13.0 - 8086:11a0) */
            Device (IPC1)
            {
                Name (_ADR, 0x00130000)
                Name (_STA, STA_VISIBLE)
            }

            /* DesignWare GDMA (00:15.0 - 8086:1497 @ 0xff192000, IRQ 32) */
            Device (GDMA)
            {
                Name (_ADR, 0x00150000)
                Name (_UID, Zero)
                Name (_STA, STA_VISIBLE)
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed(ReadWrite, 0xFF192000, 0x00001000)
                    Interrupt(ResourceConsumer, Level, ActiveHigh, Shared, ,, ) { 32 }
                })
                Method (_CRS, 0, Serialized)
                {
                    Return (RBUF)
                }
            }

            /* LPSS PWM (00:17.0 - 8086:1498) */
            Device (PWM0)
            {
                Name (_ADR, 0x00170000)
                Name (_STA, STA_VISIBLE)
            }
        }

        /* Bottom physical button (GPIO 62 = key_connect) via ACPI PRP0001 gpio-keys */
        Device (GKEY)
        {
            Name (_HID, "PRP0001")
            Name (_DDN, "Nexus Player Bottom Button")
            Name (_DEP, Package () { \_SB.PCI0.GPIO })
            Name (_STA, STA_VISIBLE)

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "gpio-keys" },
                }
            })

            Device (BTN0)
            {
                Name (_ADR, Zero)
                Name (_CRS, ResourceTemplate () {
                    GpioIo(Shared, PullUp, 0, 0, IoRestrictionInputOnly,
                        "\\_SB.PCI0.GPIO", 0, ResourceConsumer, , ) { 62 }
                })
                Name (_DSD, Package () {
                    ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                    Package () {
                        Package () { "label", "connect_button" },
                        Package () { "linux,code", 116 }, /* KEY_POWER */
                        Package () { "gpios", Package () { ^BTN0, 0, 0, 1 } }, /* GPIO_ACTIVE_LOW */
                    }
                })
            }
        }
    }
}
