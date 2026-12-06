#ifndef BW_CONSOLE_KEYS_H
#define BW_CONSOLE_KEYS_H
#include "pal/bw_pal.h"

static inline BwKeyEvent bw_console_char_key(uint32_t cp)
{
    switch (cp) {
    case 1: return (BwKeyEvent){BW_KEY_CTRL_A, 0};
    case 2: return (BwKeyEvent){BW_KEY_CTRL_B, 0};
    case 3: return (BwKeyEvent){BW_KEY_CTRL_C, 0};
    case 4: return (BwKeyEvent){BW_KEY_CTRL_D, 0};
    case 5: return (BwKeyEvent){BW_KEY_CTRL_E, 0};
    case 6: return (BwKeyEvent){BW_KEY_CTRL_F, 0};
    case 7: return (BwKeyEvent){BW_KEY_CTRL_G, 0};
    case 8: return (BwKeyEvent){BW_KEY_CTRL_H, 0};
    case 9: return (BwKeyEvent){BW_KEY_TAB, 0};
    case 10: case 13: return (BwKeyEvent){BW_KEY_ENTER, 0};
    case 11: return (BwKeyEvent){BW_KEY_CTRL_K, 0};
    case 12: return (BwKeyEvent){BW_KEY_CTRL_L, 0};
    case 14: return (BwKeyEvent){BW_KEY_CTRL_N, 0};
    case 16: return (BwKeyEvent){BW_KEY_CTRL_P, 0};
    case 18: return (BwKeyEvent){BW_KEY_CTRL_R, 0};
    case 20: return (BwKeyEvent){BW_KEY_CTRL_T, 0};
    case 21: return (BwKeyEvent){BW_KEY_CTRL_U, 0};
    case 23: return (BwKeyEvent){BW_KEY_CTRL_W, 0};
    case 27: return (BwKeyEvent){BW_KEY_ESC, 0};
    case 127: return (BwKeyEvent){BW_KEY_BACKSPACE, 0};
    default: return cp >= 32 ? (BwKeyEvent){BW_KEY_CHAR, cp} : (BwKeyEvent){BW_KEY_NONE, 0};
    }
}
#endif
