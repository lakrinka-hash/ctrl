#ifndef RGB565_H
#define RGB565_H

/**
 * @brief Macro to convert 8-bit RGB values to 16-bit RGB565 format.
 * @param r Red component (0-255).
 * @param g Green component (0-255).
 * @param b Blue component (0-255).
 * @return 16-bit RGB565 representation of the color.
 */
#define RGB565(r, g, b) ( \
    ((r & 0xF8) << 8) |   /* 5 bits red   */ \
    ((g & 0xFC) << 3) |   /* 6 bits green */ \
    ((b & 0xF8) >> 3)     /* 5 bits blue  */ \
)

/**
 * @brief Commonly used colors in RGB565 format.
 */
#define RGB565_BLACK      RGB565(0,   0,   0  )
#define RGB565_WHITE      RGB565(255, 255, 255)
#define RGB565_RED        RGB565(255, 0,   0  )
#define RGB565_GREEN      RGB565(0,   255, 0  )
#define RGB565_BLUE       RGB565(0,   0,   255)
#define RGB565_YELLOW     RGB565(255, 255, 0  )
#define RGB565_CYAN       RGB565(0,   255, 255)
#define RGB565_MAGENTA    RGB565(255, 0,   255)
#define RGB565_GRAY       RGB565(128, 128, 128)
#define RGB565_SILVER     RGB565(192, 192, 192)
#define RGB565_NAVY       RGB565(0,   0,   128)
#define RGB565_OLIVE      RGB565(128, 128, 0  )
#define RGB565_TOMATO     RGB565(255, 99,  71 )
#define RGB565_GOLD       RGB565(255, 215, 0  )
#define RGB565_BEIGE      RGB565(245, 245, 220)
#define RGB565_ORANGE     RGB565(255, 165, 0  )
#define RGB565_PURPLE     RGB565(128, 0,   128)
#define RGB565_PINK       RGB565(255, 192, 203)
#define RGB565_BROWN      RGB565(165, 42,  42 )
#define RGB565_INDIGO     RGB565(75,  0,   130)
#define RGB565_VIOLET     RGB565(238, 130, 238)

#define RGB565_DARKBLUE   RGB565(0,   0,   128)
#define RGB565_DARKGREEN  RGB565(0,   128, 0  )
#define RGB565_DARKRED    RGB565(128, 0,   0  )
#define RGB565_DARKCYAN   RGB565(0,   128, 128)

#endif // RGB565_H
