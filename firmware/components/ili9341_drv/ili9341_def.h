/**
 * @file ili9341_def.h
 * @brief ILI9341 display driver definitions
 * @version 1.2
 * @date 2025-12-08
 * 
 * Datasheet: https://www.displayfuture.com/Display/datasheet/controller/ILI9341.pdf
 */

#ifndef ILI9341_DEF_H
#define ILI9341_DEF_H

// ------------------------------------------------------------------------------
// Level 1 Commands
// ------------------------------------------------------------------------------
#define ILI9341_NOP                     0x00  // [NOP] No Operation
#define ILI9341_SOFT_RESET              0x01  // [SWRESET] Software Reset
#define ILI9341_READ_ID                 0x04  // [RDDIDIF] Read Display ID Information
#define ILI9341_READ_STATUS             0x09  // [RDDST] Read Display Status
#define ILI9341_READ_POWER_MODE         0x0A  // [RDDPM] Read Display Power Mode
#define ILI9341_READ_MADCTL             0x0B  // [RDDMADCTL] Read Display MADCTL
#define ILI9341_READ_PIXEL_FORMAT       0x0C  // [RDDCOLMOD] Read Display Pixel Format
#define ILI9341_READ_IMAGE_FORMAT       0x0D  // [RDDIM] Read Display Image Format
#define ILI9341_READ_SIGNAL_MODE        0x0E  // [RDDSM] Read Display Signal Mode
#define ILI9341_READ_SELF_DIAGNOSTIC    0x0F  // [RDDSDR] Read Display Self-Diagnostic Result

#define ILI9341_SLEEP_IN                0x10  // [SLPIN] Sleep In
#define ILI9341_SLEEP_OUT               0x11  // [SLPOUT] Sleep Out
#define ILI9341_PARTIAL_MODE            0x12  // [PTLON] Partial Mode On
#define ILI9341_NORMAL_MODE             0x13  // [NORON] Normal Display Mode On

#define ILI9341_INVERT_OFF              0x20  // [DINVOFF] Display Inversion Off
#define ILI9341_INVERT_ON               0x21  // [DINVON] Display Inversion On
#define ILI9341_GAMMA_SET               0x26  // [GAMSET] Gamma Set
#define ILI9341_DISPLAY_OFF             0x28  // [DISPOFF] Display Off
#define ILI9341_DISPLAY_ON              0x29  // [DISPON] Display On
#define ILI9341_COL_ADDR_SET            0x2A  // [CASET] Column Address Set
#define ILI9341_PAGE_ADDR_SET           0x2B  // [PASET] Page Address Set
#define ILI9341_MEMORY_WRITE            0x2C  // [RAMWR] Memory Write
#define ILI9341_COLOR_SET               0x2D  // [RGBSET] Color Set
#define ILI9341_MEMORY_READ             0x2E  // [RAMRD] Memory Read

#define ILI9341_PARTIAL_AREA            0x30  // [PLTAR] Partial Area
#define ILI9341_VERTICAL_SCROLLING      0x33  // [VSCRDEF] Vertical Scrolling Definition
#define ILI9341_TEARING_EFFECT_OFF      0x34  // [TEOFF] Tearing Effect Line Off
#define ILI9341_TEARING_EFFECT_ON       0x35  // [TEON] Tearing Effect Line On
#define ILI9341_MEM_ADDR_CTRL           0x36  // [MADCTL] Memory Access Control
#define ILI9341_V_SCROLL_START_ADDR     0x37  // [VSCRSADD] Vertical Scrolling Start Address
#define ILI9341_IDLE_MODE_OFF           0x38  // [IDMOFF] Idle Mode Off
#define ILI9341_IDLE_MODE_ON            0x39  // [IDMON] Idle Mode On
#define ILI9341_PIXEL_FORMAT            0x3A  // [PIXSET] COLMOD: Pixel Format Set
#define ILI9341_WRITE_MEM_CONTINUE      0x3C  // [Write_Memory_Continue]
#define ILI9341_READ_MEM_CONTINUE       0x3E  // [Read_Memory_Continue]

#define ILI9341_SET_SCANLINE            0x44  // [Set_Tear_Scanline]
#define ILI9341_GET_SCANLINE            0x45  // [Get_Scanline]

#define ILI9341_WRITE_BRIGHT            0x51  // [WRDISBV] Write Display Brightness Value
#define ILI9341_READ_BRIGHT             0x52  // [RDDISBV] Read Display Brightness Value
#define ILI9341_WRITE_CTRL              0x53  // [WRCTRLD] Write Control Display
#define ILI9341_READ_CTRL               0x54  // [RDCTRLD] Read Control Display
#define ILI9341_WRITE_CABC              0x55  // [WRCABC] Write Content Adaptive Brightness Control
#define ILI9341_READ_CABC               0x56  // [RDCABC] Read Content Adaptive Brightness Control
#define ILI9341_WRITE_CABC_MIN          0x5E  // [Backlight Control 1] Write CABC Minimum Brightness
#define ILI9341_READ_CABC_MIN           0x5F  // [Backlight Control 1] Read CABC Minimum Brightness

#define ILI9341_READID_1                0xDA  // [RDID1] Read ID1
#define ILI9341_READID_2                0xDB  // [RDID2] Read ID2
#define ILI9341_READID_3                0xDC  // [RDID3] Read ID3

// ------------------------------------------------------------------------------
// Level 2 Commands
// ------------------------------------------------------------------------------
#define ILI9341_RGB_SIGNAL_CTRL         0xB0  // [IFMODE] RGB Interface Signal Control
#define ILI9341_FRAME_CTRL_NORMAL       0xB1  // [FRMCTR1] Frame Rate Control (In Normal Mode / Full Colors)
#define ILI9341_FRAME_CTRL_IDLE         0xB2  // [FRMCTR2] Frame Rate Control (In Idle Mode / 8 Colors)
#define ILI9341_FRAME_CTRL_PARTIAL      0xB3  // [FRMCTR3] Frame Rate Control (In Partial Mode / Full Colors)
#define ILI9341_INVERSION_CTRL          0xB4  // [INVTR] Display Inversion Control
#define ILI9341_BLANKING_PORCH_CTRL     0xB5  // [PRCTR] Blanking Porch Control
#define ILI9341_DISPLAY_FUNC_CTRL       0xB6  // [DISCTRL] Display Function Control
#define ILI9341_ENTRY_MODE              0xB7  // [ETMOD] Entry Mode Set
#define ILI9341_BACK_LIGHT_CTRL1        0xB8  // [Backlight Control 1]
#define ILI9341_BACK_LIGHT_CTRL2        0xB9  // [Backlight Control 2]
#define ILI9341_BACK_LIGHT_CTRL3        0xBA  // [Backlight Control 3]
#define ILI9341_BACK_LIGHT_CTRL4        0xBB  // [Backlight Control 4]
#define ILI9341_BACK_LIGHT_CTRL5        0xBC  // [Backlight Control 5]
#define ILI9341_BACK_LIGHT_CTRL7        0xBE  // [Backlight Control 7]
#define ILI9341_BACK_LIGHT_CTRL8        0xBF  // [Backlight Control 8]

#define ILI9341_POWER_CTRL1             0xC0  // [PWCTRL1] Power Control 1
#define ILI9341_POWER_CTRL2             0xC1  // [PWCTRL2] Power Control 2
#define ILI9341_VCOM_CTRL1              0xC5  // [VMCTRL1] VCOM Control 1
#define ILI9341_VCOM_CTRL2              0xC7  // [VMCTRL2] VCOM Control 2

#define ILI9341_NV_MEMORY_WRITE         0xD0  // [NVMWR] NV Memory Write
#define ILI9341_NV_MEMORY_KEY           0xD1  // [NVMPKEY] NV Memory Protection Key
#define ILI9341_NV_MEMORY_STATUS_READ   0xD2  // [RDNVM] NV Memory Status Read
#define ILI9341_READ_ID4                0xD3  // [RDID4] Read ID4

#define ILI9341_POSITIVE_GAMM_CORR      0xE0  // [PGAMCTRL] Positive Gamma Correction
#define ILI9341_NEGATIVE_GAMM_CORR      0xE1  // [NGAMCTRL] Negative Gamma Correction
#define ILI9341_DIGITAL_GAMM_CTRL1      0xE2  // [DGAMCTRL] Digital Gamma Control 1
#define ILI9341_DIGITAL_GAMM_CTRL2      0xE3  // [DGAMCTRL] Digital Gamma Control 2

#define ILI9341_INTERFACE_CTRL          0xF6  // [IFCTL] Interface Control

// ------------------------------------------------------------------------------
// Extend register commands
// ------------------------------------------------------------------------------
#define ILI9341_POWER_CTRL_A            0xCB  // [Power Control A]
#define ILI9341_POWER_CTRL_B            0xCF  // [Power Control B]
#define ILI9341_DRV_TIMING_CTRL_A       0xE8  // [Driver Timing Control A]
#define ILI9341_DRV_TIMING_CTRL_B       0xEA  // [Driver Timing Control B]
#define ILI9341_POWER_SEQ_CTRL          0xED  // [Power on Sequence Control]
#define ILI9341_3GAMM_CTRL              0xF2  // [Enable 3 gamma]
#define ILI9341_PUMP_CTRL               0xF7  // [Pump Ratio Control]

// ------------------------------------------------------------------------------
// MEM_ADDR_CTRL [MADCTL] Flags (Memory Access Control)
// ------------------------------------------------------------------------------
#define ILI9341_MADCTL_MY               0x80  // Row Address Order
#define ILI9341_MADCTL_MX               0x40  // Column Address Order
#define ILI9341_MADCTL_MV               0x20  // Row/Column Exchange
#define ILI9341_MADCTL_ML               0x10  // Vertical Refresh Order
#define ILI9341_MADCTL_RGB              0x00  // RGB Color Order
#define ILI9341_MADCTL_BGR              0x08  // BGR Color Order
#define ILI9341_MADCTL_MH               0x04  // Horizontal Refresh Order

// ------------------------------------------------------------------------------
// End of ILI9341 Command Definitions
// ------------------------------------------------------------------------------

#endif // ILI9341_DEF_H