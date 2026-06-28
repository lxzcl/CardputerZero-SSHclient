
#include <WiFi.h>
#include <M5Cardputer.h>
#include <SD.h>
#include <FS.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "libssh_esp32.h"
#include <libssh/libssh.h>

#define BGCOLOR TFT_BLACK
#define FGCOLOR TFT_WHITE

// 调试：设为 0 关闭所有调试，1 开启键盘调试
#define KBD_DEBUG 0

// ---------- 前置声明 ----------
void saveWiFiCredentials(const char* ssid, const char* password);
void saveSSHCredentials(const char* host, const char* user, const char* password);
bool loadWiFiCredentials(String& ssid, String& password);
bool loadSSHCredentials(String& host, String& user, String& password);

// ---------- 全局凭据 ----------
String ssid;
String password;
String ssh_host;
String ssh_user;
String ssh_password;
bool g_sdAvailable = false;

// ---------- 路径常量 ----------
const char* SSH_CRED_FILE = "/sshclient/session.ssh";
const char* WIFI_CRED_FILE = "/sshclient/session.wifi";

// ---------- SSH 会话 UI：避免 loop() 与 sshTask 双核同时 poll/update M5 ----------
volatile bool g_sshSessionOwnsM5 = false;

// ---------- M5Cardputer 辅助变量 ----------
M5Canvas canvas(&M5Cardputer.Display);
int lineHeight;

static void parseCSIIntList(const String& seq, int* out, int maxn, int& count) {
    count = 0;
    if (maxn <= 0) return;
    String num = "";
    for (size_t i = 0; i < seq.length(); i++) {
        char c = seq[i];
        if (c >= '0' && c <= '9') {
            num += c;
        } else if (c == ';' || c == ':') {
            if (num.length() > 0 && count < maxn) {
                out[count++] = num.toInt();
                num = "";
            }
        }
    }
    if (num.length() > 0 && count < maxn) {
        out[count++] = num.toInt();
    }
    if (count == 0 && maxn > 0) {
        out[0] = 0;
        count = 1;
    }
}

static uint16_t map256ColorToTft(int n) {
    if (n < 0) n = 0;
    if (n > 255) n = 255;
    if (n < 8) {
        static const uint16_t c8[] = {
            TFT_BLACK, TFT_RED, TFT_GREEN, TFT_YELLOW,
            TFT_BLUE, TFT_MAGENTA, TFT_CYAN, TFT_WHITE
        };
        return c8[n];
    }
    if (n < 16) {
        static const uint16_t c16[] = {
            TFT_BLACK, TFT_RED, TFT_GREEN, TFT_YELLOW,
            TFT_BLUE, TFT_MAGENTA, TFT_CYAN, TFT_WHITE,
            TFT_BLACK, TFT_RED, TFT_GREEN, TFT_YELLOW,
            TFT_BLUE, TFT_MAGENTA, TFT_CYAN, TFT_WHITE
        };
        return c16[n - 8];
    }
    if (n >= 232) {
        int g = (n - 232) * 255 / 23;
        uint8_t u = (uint8_t)g;
        return M5Cardputer.Display.color565(u, u, u);
    }
    n -= 16;
    int b = n % 6;
    int g = (n / 6) % 6;
    int r = n / 36;
    auto v = [](int x) -> uint8_t {
        if (x == 0) return 0;
        return (uint8_t)(55 + x * 40);
    };
    return M5Cardputer.Display.color565(v(r), v(g), v(b));
}

#if KBD_DEBUG
static unsigned long g_lastArrowKeyMs = 0;
static int g_debugRecvCount = 0;
#endif

static void sshWriteBytes(ssh_channel channel, const void* data, size_t len) {
    if (!channel || !data || len == 0) return;
    const char* p = (const char*)data;
    size_t off = 0;
    int retries = 0;
    while (off < len) {
        int w = ssh_channel_write(channel, p + off, (uint32_t)(len - off));
        if (w > 0) {
            off += (size_t)w;
            retries = 0;
        } else if ((w == SSH_AGAIN || w == 0) && retries++ < 20) {
            vTaskDelay(1);
        } else {
            break;
        }
    }
}

static void sshWriteCStr(ssh_channel channel, const char* s) {
    if (s) sshWriteBytes(channel, s, strlen(s));
}

// ================== 键盘处理 ==================

// 兼容 M5Cardputer 1.1.1 的物理 HID，以及新版库 Fn 层返回的方向键 HID。
static bool trySendFnArrow(ssh_channel channel, uint8_t hid, bool applicationCursorKeys, bool& consumed) {
    char final = 0;
    if (hid == 0x33 || hid == 0x52) final = 'A';       // 上
    else if (hid == 0x36 || hid == 0x50) final = 'D';  // 左
    else if (hid == 0x37 || hid == 0x51) final = 'B';  // 下
    else if (hid == 0x38 || hid == 0x4F) final = 'C';  // 右
    if (final) {
        char arrowSeq[4] = {'\x1b', '[', 0, 0};
        arrowSeq[1] = applicationCursorKeys ? 'O' : '[';
        arrowSeq[2] = final;
        sshWriteCStr(channel, arrowSeq);
#if KBD_DEBUG
        g_lastArrowKeyMs = millis();
#endif
        consumed = true;
        return true;
    }
    return false;
}

static bool trySendFnKey(ssh_channel channel, uint8_t hid, bool& consumed) {
    int fn = 0;
    if (hid >= 0x3A && hid <= 0x45) fn = hid - 0x3A + 1;       // 新版 Fn 层
    else if (hid >= 0x1E && hid <= 0x26) fn = hid - 0x1E + 1;  // 旧版 Fn+1..9
    else if (hid == 0x27) fn = 10;                             // 旧版 Fn+0
    else if (hid == 0x2D) fn = 11;                             // 旧版 Fn+-
    else if (hid == 0x2E) fn = 12;                             // 旧版 Fn+=
    if (!fn) return false;

    static const char* seqs[] = {
        "\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS",
        "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~",
        "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~"
    };
    sshWriteCStr(channel, seqs[fn - 1]);
    consumed = true;
    return true;
}

static void sendFnAndSpecialKeys(ssh_channel channel, Keyboard_Class::KeysState& st,
                                 bool applicationCursorKeys, bool& consumed) {
    consumed = false;
    
    // 只有在按下 Fn 键时才处理方向键
    if (st.fn) {
        for (uint8_t hid : st.hid_keys) {
            if (trySendFnArrow(channel, hid, applicationCursorKeys, consumed)) return;
        }
    }
    
    // 其他 Fn+组合键
    if (st.fn && st.del) {
        sshWriteCStr(channel, "\x1b[3~");
        consumed = true;
        return;
    }

    // Fn+反引号 = ESC
    if (st.fn) {
        for (char c : st.word) {
            if (c == '`') {
                sshWriteBytes(channel, "\x1b", 1);
                consumed = true;
                return;
            }
        }
    }

    // Fn+波浪号键 (HID 0x35) = ESC
    if (st.fn) {
        for (uint8_t hid : st.hid_keys) {
            if (hid == 0x35 || hid == 0x29) {
                sshWriteBytes(channel, "\x1b", 1);
                consumed = true;
                return;
            }
        }
    }

    // Fn+数字行发送 F1-F12，兼容旧版物理 HID 和新版 Fn 层 HID。
    if (st.fn) {
        for (uint8_t hid : st.hid_keys) {
            if (trySendFnKey(channel, hid, consumed)) return;
        }
    }

    if (st.fn) consumed = true;  // Fn 键本身不发送
}

static void sendCtrlChord(ssh_channel channel, char c, bool& consumed) {
    c = (char)toupper((unsigned char)c);
    if (c >= 'A' && c <= 'Z') {
        char cc = (char)((int)c - 0x40);
        sshWriteBytes(channel, &cc, 1);
        consumed = true;
        return;
    }
    switch (c) {
        case '[':
        case '{':
            sshWriteBytes(channel, "\x1b", 1);
            consumed = true;
            break;
        case '\\':
        case '|':
            sshWriteBytes(channel, "\x1c", 1);
            consumed = true;
            break;
        case ']':
        case '}':
            sshWriteBytes(channel, "\x1d", 1);
            consumed = true;
            break;
        case '^':
            sshWriteBytes(channel, "\x1e", 1);
            consumed = true;
            break;
        case '_':
        case '-':
            sshWriteBytes(channel, "\x1f", 1);
            consumed = true;
            break;
        case ' ':
        case '@': {
            const char nul = '\0';
            sshWriteBytes(channel, &nul, 1);
            consumed = true;
            break;
        }
        case '?': {
            const char del = 0x7F;
            sshWriteBytes(channel, &del, 1);
            consumed = true;
            break;
        }
        default:
            break;
    }
}

static void sendKeyboardToSsh(ssh_channel channel, Keyboard_Class::KeysState& st,
                              bool applicationCursorKeys) {
    bool consumed = false;

    sendFnAndSpecialKeys(channel, st, applicationCursorKeys, consumed);
    if (consumed) return;
    if (st.fn) return;

    bool hasAltTarget = st.tab || st.enter || st.del || !st.word.empty();
    if (st.alt && hasAltTarget) {
        sshWriteBytes(channel, "\x1b", 1);
    }

    if (st.tab) {
        if (st.shift) {
            sshWriteCStr(channel, "\x1b[Z");
        } else {
            const char t = '\t';
            sshWriteBytes(channel, &t, 1);
        }
        return;
    }

    if (st.ctrl && st.enter) {
        char lf = '\n';
        sshWriteBytes(channel, &lf, 1);
        return;
    }

    if (st.ctrl) {
        for (char c : st.word) {
            bool one = false;
            sendCtrlChord(channel, c, one);
            (void)one;
        }
        return;
    }

    if (st.enter) {
        sshWriteBytes(channel, "\r", 1);
        return;
    }

    if (st.del) {
        char backspace = 0x7F;
        sshWriteBytes(channel, &backspace, 1);
        return;
    }

    for (char c : st.word) {
        sshWriteBytes(channel, &c, 1);
    }
}

static uint64_t currentKeyboardMask() {
    uint64_t mask = 0;
    for (const auto& key : M5Cardputer.Keyboard.keyList()) {
        int bit = key.y * 14 + key.x;
        if (bit >= 0 && bit < 64) {
            mask |= (uint64_t)1 << bit;
        }
    }
    return mask;
}

// ================== wcwidth 实现 (基于 xterm 标准) ==================
// 源自 xterm 的 wcwidth.c - Thomas Dickey 的实现
// 参考: https://invisible-island.net/xterm/ctlseqs/ctlseqs.html

struct Interval {
    uint32_t first;
    uint32_t last;
};

// 双宽字符区间 (WIDTH-W)
static const Interval doublewidth[] = {
    { 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x2329, 0x232A },
    { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 },
    { 0x25FD, 0x25FE }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 },
    { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 },
    { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 },
    { 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA },
    { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 }, { 0x26FA, 0x26FA },
    { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B },
    { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E },
    { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 },
    { 0x27A1, 0x27A1 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
    { 0x2934, 0x2935 }, { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 },
    { 0x2B55, 0x2B55 }, { 0x2E80, 0x2E99 }, { 0x2E9B, 0x2EF3 },
    { 0x2F00, 0x2FD5 }, { 0x2FF0, 0x3029 }, { 0x3038, 0x303A },
    { 0x3041, 0x3096 }, { 0x309B, 0x30FF }, { 0x3105, 0x312F },
    { 0x3131, 0x318E }, { 0x3190, 0x31E5 }, { 0x31F0, 0x31FF },
    { 0x321F, 0x321F }, { 0x3250, 0x3250 }, { 0x3251, 0x325F },
    { 0x327F, 0x327F }, { 0x32CC, 0x32CF }, { 0x32FF, 0x32FF },
    { 0x3377, 0x337A }, { 0x33DE, 0x33DF }, { 0x33FF, 0x33FF },
    { 0xA960, 0xA97C }, { 0xAC00, 0xD7A3 }, { 0xD7B0, 0xD7C6 },
    { 0xD7CB, 0xD7FB }, { 0xF900, 0xFA6D }, { 0xFA70, 0xFAD9 },
    { 0xFE10, 0xFE19 }, { 0xFE30, 0xFE52 }, { 0xFE54, 0xFE66 },
    { 0xFE68, 0xFE6B }, { 0xFF01, 0xFF60 }, { 0xFFE0, 0xFFE6 },
    { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E },
    { 0x1F191, 0x1F19A }, { 0x1F200, 0x1F202 }, { 0x1F210, 0x1F23B },
    { 0x1F240, 0x1F248 }, { 0x1F250, 0x1F251 }, { 0x1F260, 0x1F265 },
    { 0x1F300, 0x1F320 }, { 0x1F32D, 0x1F335 }, { 0x1F337, 0x1F37C },
    { 0x1F37E, 0x1F393 }, { 0x1F3A0, 0x1F3CA }, { 0x1F3CF, 0x1F3D3 },
    { 0x1F3E0, 0x1F3F0 }, { 0x1F3F4, 0x1F3F4 }, { 0x1F3F8, 0x1F43E },
    { 0x1F440, 0x1F440 }, { 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D },
    { 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F579 }, { 0x1F57A, 0x1F57A },
    { 0x1F587, 0x1F587 }, { 0x1F58A, 0x1F58D }, { 0x1F595, 0x1F596 },
    { 0x1F5A4, 0x1F5A5 }, { 0x1F5FB, 0x1F64F }, { 0x1F680, 0x1F6C5 },
    { 0x1F6CC, 0x1F6CC }, { 0x1F6D0, 0x1F6D2 }, { 0x1F6EB, 0x1F6EC },
    { 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB }, { 0x1F90C, 0x1F93A },
    { 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F978 }, { 0x1F97A, 0x1F9CB },
    { 0x1F9CD, 0x1F9FF }, { 0x1FA70, 0x1FA73 }, { 0x1FA78, 0x1FA7A },
    { 0x1FA80, 0x1FA82 }, { 0x1FA90, 0x1FA95 }, { 0x1FAE0, 0x1FAE7 },
    { 0x1FAF0, 0x1FAF8 },
};

// CJK 统一表意文字 (4E00-9FFF 是最常用的汉字)
static const Interval cjk[] = {
    { 0x4E00, 0x9FFF },   // CJK Unified Ideographs
    { 0x3400, 0x4DBF },   // CJK Unified Ideographs Extension A
    { 0x20000, 0x2A6DF },  // CJK Unified Ideographs Extension B
    { 0x2A700, 0x2B73F },  // CJK Unified Ideographs Extension C
    { 0x2B740, 0x2B81F },  // CJK Unified Ideographs Extension D
    { 0x2B820, 0x2CEAF },  // CJK Unified Ideographs Extension E
    { 0x2CEB0, 0x2EBE0 },  // CJK Unified Ideographs Extension F
    { 0x3000, 0x303F },    // CJK Symbols and Punctuation
    { 0xFF00, 0xFFEF },    // Halfwidth and Fullwidth Forms
};

// 控制字符 (宽度为 0)
static const Interval controlChars[] = {
    { 0x0000, 0x001F },   // C0 controls
    { 0x007F, 0x009F },   // DEL and C1 controls
};

// 组合字符 (宽度为 0)
static const Interval combining[] = {
    { 0x0300, 0x036F },   // Combining Diacritical Marks
    { 0x0483, 0x0489 },   // Combining Diacritical Marks Supplement
    { 0x0591, 0x05BD },   // Hebrew Marks
    { 0x05BF, 0x05BF },   // 
    { 0x05C1, 0x05C2 },   // 
    { 0x05C4, 0x05C5 },   // 
    { 0x05C7, 0x05C7 },   // 
    { 0x0600, 0x0605 },   // Arabic
    { 0x0610, 0x061A },   // Arabic
    { 0x064B, 0x065F },   // Arabic
    { 0x0670, 0x0670 },   // 
    { 0x06D6, 0x06DC },   // Arabic
    { 0x06DF, 0x06E4 },   // Arabic
    { 0x06E7, 0x06E8 },   // Arabic
    { 0x06EA, 0x06ED },   // Arabic
    { 0x070F, 0x070F },   // Syriac
    { 0x0711, 0x0711 },   // 
    { 0x0730, 0x074A },   // Syriac
    { 0x07A6, 0x07B0 },   // Thaana
    { 0x0901, 0x0902 },   // Devanagari
    { 0x093C, 0x093C },   // Devanagari
    { 0x0941, 0x0948 },   // Devanagari
    { 0x094D, 0x094D },   // Devanagari
    { 0x0951, 0x0954 },   // Devanagari
    { 0x0962, 0x0963 },   // Devanagari
    { 0x0981, 0x0981 },   // Bengali
    { 0x09BC, 0x09BC },   // Bengali
    { 0x09BE, 0x09BE },   // Bengali
    { 0x09C1, 0x09C4 },   // Bengali
    { 0x09CD, 0x09CD },   // Bengali
    { 0x09E2, 0x09E3 },   // Bengali
    { 0x0A01, 0x0A02 },   // Gurmukhi
    { 0x0A3C, 0x0A3C },   // Gurmukhi
    { 0x0A41, 0x0A42 },   // Gurmukhi
    { 0x0A47, 0x0A48 },   // Gurmukhi
    { 0x0A4B, 0x0A4D },   // Gurmukhi
    { 0x0A51, 0x0A51 },   // Gurmukhi
    { 0x0A70, 0x0A71 },   // Gurmukhi
    { 0x0A75, 0x0A75 },   // Gurmukhi
    { 0x0ABC, 0x0ABC },   // Gujarati
    { 0x0ACD, 0x0ACD },   // Gujarati
    { 0x0AE2, 0x0AE3 },   // Gujarati
    { 0x0B01, 0x0B01 },   // Oriya
    { 0x0B3C, 0x0B3C },   // Oriya
    { 0x0B3E, 0x0B3E },   // Oriya
    { 0x0B41, 0x0B44 },   // Oriya
    { 0x0B4D, 0x0B4D },   // Oriya
    { 0x0B56, 0x0B56 },   // Oriya
    { 0x0B62, 0x0B63 },   // Oriya
    { 0x0B82, 0x0B82 },   // Tamil
    { 0x0BBE, 0x0BBE },   // Tamil
    { 0x0BC0, 0x0BC0 },   // Tamil
    { 0x0BCD, 0x0BCD },   // Tamil
    { 0x0C3E, 0x0C40 },   // Telugu
    { 0x0C46, 0x0C48 },   // Telugu
    { 0x0C4A, 0x0C4D },   // Telugu
    { 0x0C55, 0x0C56 },   // Telugu
    { 0x0C62, 0x0C63 },   // Telugu
    { 0x0CBC, 0x0CBC },   // Kannada
    { 0x0CBF, 0x0CBF },   // Kannada
    { 0x0CC6, 0x0CC6 },   // Kannada
    { 0x0CCC, 0x0CCD },   // Kannada
    { 0x0CE2, 0x0CE3 },   // Kannada
    { 0x0D41, 0x0D44 },   // Malayalam
    { 0x0D4D, 0x0D4D },   // Malayalam
    { 0x0D62, 0x0D63 },   // Malayalam
    { 0x0DCA, 0x0DCA },   // Sinhala
    { 0x0DD2, 0x0DD4 },   // Sinhala
    { 0x0DD6, 0x0DD6 },   // Sinhala
    { 0x0E31, 0x0E31 },   // Thai
    { 0x0E34, 0x0E3A },   // Thai
    { 0x0E47, 0x0E4E },   // Thai
    { 0x0EB1, 0x0EB1 },   // Lao
    { 0x0EB4, 0x0EB9 },   // Lao
    { 0x0EBB, 0x0EBC },   // Lao
    { 0x0EC8, 0x0ECD },   // Lao
    { 0x0F18, 0x0F19 },   // Tibetan
    { 0x0F35, 0x0F35 },   // Tibetan
    { 0x0F37, 0x0F37 },   // Tibetan
    { 0x0F39, 0x0F39 },   // Tibetan
    { 0x0F71, 0x0F7E },   // Tibetan
    { 0x0F80, 0x0F84 },   // Tibetan
    { 0x0F86, 0x0F87 },   // Tibetan
    { 0x0FC5, 0x0FC5 },   // Tibetan
    { 0x102D, 0x1030 },   // Myanmar
    { 0x1032, 0x1037 },   // Myanmar
    { 0x1039, 0x103A },   // Myanmar
    { 0x1058, 0x1059 },   // Myanmar
    { 0x105E, 0x1060 },   // Myanmar
    { 0x1712, 0x1714 },   // Tagalog
    { 0x1732, 0x1734 },   // Hanunoo
    { 0x1752, 0x1753 },   // Buhid
    { 0x1772, 0x1773 },   // Tagbanwa
    { 0x180B, 0x180D },   // Mongolian
    { 0x1885, 0x1886 },   // Mongolian
    { 0x18A9, 0x18A9 },   // Mongolian
    { 0x1920, 0x1922 },   // Limbu
    { 0x1927, 0x1928 },   // Limbu
    { 0x1932, 0x1932 },   // Limbu
    { 0x1939, 0x193B },   // Limbu
    { 0x200B, 0x200F },   // Zero-width characters
    { 0x2028, 0x202E },   // Specials
    { 0x2060, 0x2064 },   // 
    { 0x206A, 0x206F },   // 
    { 0x20D0, 0x20DC },   // Combining Diacritical Marks for Symbols
    { 0x20DD, 0x20E0 },   // 
    { 0x20E2, 0x20E4 },   // 
    { 0x20E5, 0x20F0 },   // 
    { 0x2126, 0x2126 },   // Ohm sign
    { 0x212A, 0x212B },   // Kelvin sign, Angstrom sign
    { 0x2329, 0x232A },   // Angle brackets
    { 0x2E80, 0x2E99 },   // CJK Radicals Supplement
    { 0x2E9B, 0x2EF3 },   // CJK Radicals Supplement
    { 0x2F00, 0x2FD5 },   // Kangxi Radicals
    { 0xFE00, 0xFE0F },   // Variation Selectors
    { 0xFE10, 0xFE16 },   // Vertical forms
    { 0xFE19, 0xFE19 },   // 
    { 0xFE30, 0xFE44 },   // CJK Compatibility Forms
    { 0xFE47, 0xFE48 },   // CJK Compatibility Forms
    { 0xFEFF, 0xFEFF },   // BOM / ZWNBSP
    { 0xFF61, 0xFF9F },   // Halfwidth and Fullwidth Forms (punctuation)
    { 0xFFF9, 0xFFFC },   // Interlinear annotations
    { 0x1D167, 0x1D169 }, // Musical Symbols
    { 0x1D16D, 0x1D172 }, // Musical Symbols
    { 0x1D17B, 0x1D182 }, // Musical Symbols
    { 0x1D185, 0x1D18B }, // Musical Symbols
    { 0x1D1AA, 0x1D1AD }, // Musical Symbols
};

// 标准 wcwidth 实现 (基于 xterm/libvte)
// 返回: -1 = 控制字符, 0 = 无宽度, 1 = 标准宽度, 2 = 双宽
static int mk_wcwidth(uint32_t ucs) {
    // 二分查找辅助函数
    #define IN_INTERVAL(cp, table, count) ({ \
        size_t lo_ = 0, hi_ = count; \
        int found_ = 0; \
        while (lo_ < hi_) { \
            size_t mid_ = (lo_ + hi_) / 2; \
            if (cp < table[mid_].first) { \
                hi_ = mid_; \
            } else if (cp > table[mid_].last) { \
                lo_ = mid_ + 1; \
            } else { \
                found_ = 1; \
                break; \
            } \
        } \
        found_; \
    })

    // 空字符宽度为 0
    if (ucs == 0) return 0;
    
    // C0 控制字符 (0x00-0x1F) 返回 -1
    if (ucs < 0x20) return -1;
    
    // DEL 和 C1 控制字符 (0x7F-0x9F) 返回 -1
    if ((ucs >= 0x7F && ucs <= 0x9F) || ucs == 0xAD) return -1;
    
    // 组合字符宽度为 0
    if (IN_INTERVAL(ucs, combining, sizeof(combining)/sizeof(Interval))) {
        return 0;
    }
    
    // CJK 统一表意文字 (汉字) 双宽
    if (IN_INTERVAL(ucs, cjk, sizeof(cjk)/sizeof(Interval))) {
        return 2;
    }
    
    // 双宽字符
    if (IN_INTERVAL(ucs, doublewidth, sizeof(doublewidth)/sizeof(Interval))) {
        return 2;
    }
    
    // 默认宽度为 1
    return 1;
}

// ================== 增强型终端模拟器 ==================
class Terminal {
public:
    struct Cell {
        char ch;           // ASCII 字符或 UTF-8 首字节
        uint8_t width;    // 字符宽度: 0=无宽度(跟随), 1=标准, 2=双宽
        uint8_t utf8[4];  // 完整 UTF-8 序列
        uint8_t utf8Len;  // UTF-8 长度 (0 或 2-4)
        uint16_t fg, bg;
        bool dirty;
    };

    Terminal(int cols, int rows) : cols_(cols), rows_(rows) {
        buf_ = new Cell[cols * rows];
        savedCursorX_ = 0;
        savedCursorY_ = 0;
        reset();
    }

    ~Terminal() { delete[] buf_; }

    void reset() {
        for (int i = 0; i < cols_ * rows_; i++) {
            buf_[i].ch = ' ';
            buf_[i].width = 1;
            buf_[i].utf8Len = 0;
            buf_[i].fg = TFT_WHITE;
            buf_[i].bg = TFT_BLACK;
            buf_[i].dirty = true;
        }
        cursorX_ = cursorY_ = 0;
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
        savedCursorX_ = 0;
        savedCursorY_ = 0;
        needClear_ = true;
        fgColor_ = TFT_WHITE;
        bgColor_ = TFT_BLACK;
        immediateRender_ = true;
        bold_ = false;
        reverse_ = false;
        lineDrawing_ = false;
        cursorShown_ = true;
        utf8Len_ = 0;
        // 强制丢弃所有未处理转义状态
        escapeState_ = NONE;
    }

    void processByte(uint8_t c) {
        if (escapeState_ == NONE) {
            if (c == 0x1B) {
                escapeState_ = ESC;
            } else if (c >= 0x80) {
                appendUtf8Byte(c);
            } else if (c == '\t') {
                int nextTabCol = ((cursorX_ / 8) + 1) * 8;
                if (nextTabCol <= cursorX_) nextTabCol += 8;
                while (cursorX_ < nextTabCol && cursorX_ < cols_) {
                    putChar(' ');
                }
            } else if (c == '\r') {
                cursorX_ = 0;
            } else if (c == '\n') {
                lineFeed();
            } else if (c == '\b') {
                // BS 只左移光标，不擦字符（readline/htop 用 \b 定位）
                if (cursorX_ > 0) {
                    noteCursorJump(cursorX_ - 1, cursorY_);
                }
            } else if (c == 0x7F) {
                if (cursorX_ > 0) {
                    cursorX_--;
                    blankCell(buf_[cursorY_ * cols_ + cursorX_]);
                    markDirtyForCursorPosition(cursorX_, cursorY_);
                }
            } else if (c >= 32) {
                putChar(c);
            }
        } else if (escapeState_ == ESC) {
            if (c == '[') {
                escapeState_ = CSI;
                csiSeq_ = "";
            } else if (c == ']') {
                escapeState_ = OSC;
                oscSeq_ = "";
            } else if (c == '7') {      // DECSC
                savedCursorX_ = cursorX_;
                savedCursorY_ = cursorY_;
                escapeState_ = NONE;
            } else if (c == '8') {      // DECRC
                noteCursorJump(savedCursorX_, savedCursorY_);
                escapeState_ = NONE;
            } else if (c == 's') {      // save cursor (ANSI)
                savedCursorX_ = cursorX_;
                savedCursorY_ = cursorY_;
                escapeState_ = NONE;
            } else if (c == 'u') {      // restore cursor (ANSI)
                noteCursorJump(savedCursorX_, savedCursorY_);
                escapeState_ = NONE;
            } else if (c == '(') {
                escapeState_ = CHARSET;
            } else {
                escapeState_ = NONE;
            }
        } else if (escapeState_ == CHARSET) {
            if (c == '0') {
                lineDrawing_ = true;
            } else if (c == 'B') {
                lineDrawing_ = false;
            }
            escapeState_ = NONE;
        } else if (escapeState_ == CSI) {
            if ((c >= '0' && c <= '9') || c == ';' || c == ':' || c == '?') {
                if (csiSeq_.length() < 64) csiSeq_ += (char)c;
            } else {
                handleCSI(c);
                escapeState_ = NONE;
            }
        } else if (escapeState_ == OSC) {
            if (c == '\x07') {
                handleOSC();
                escapeState_ = NONE;
            } else if (c == 0x1B) {
                escapeState_ = OSC_ESC;
            } else {
                if (oscSeq_.length() < 256) oscSeq_ += (char)c;
            }
        } else if (escapeState_ == OSC_ESC) {
            if (c == '\\') {
                handleOSC();
                escapeState_ = NONE;
            } else {
                if (oscSeq_.length() < 256) oscSeq_ += '\x1b';
                if (oscSeq_.length() < 256) oscSeq_ += (char)c;
                escapeState_ = OSC;
            }
        }
    }

    bool needsImmediateRender() const { return immediateRender_; }
    void clearImmediateRender() { immediateRender_ = false; }

    void render(M5GFX &display) {
        if (needClear_) {
            display.fillScreen(TFT_BLACK);
            needClear_ = false;
            for (int i = 0; i < rows_ * cols_; i++) {
                buf_[i].dirty = true;
            }
        }

        int charWidth = display.fontWidth();
        int charHeight = display.fontHeight();
        for (int y = 0; y < rows_; y++) {
            for (int x = 0; x < cols_; x++) {
                // 跳过 width=0 的跟随单元格（属于前一个双宽字符）
                if (buf_[y * cols_ + x].width == 0) continue;
                
                Cell &cell = buf_[y * cols_ + x];
                if (cell.dirty) {
                    int px = x * charWidth;
                    int py = y * charHeight;
                    display.setTextColor(cell.fg, cell.bg);
                    display.setCursor(px, py);
                    
                    // 打印字符
                    if (cell.utf8Len > 0) {
                        // UTF-8 多字节字符
                        char str[5] = {0};
                        memcpy(str, cell.utf8, cell.utf8Len);
                        display.print(str);
                    } else {
                        display.print(cell.ch);
                    }
                    cell.dirty = false;
                }
            }
        }
    }

    bool cursorShown() const { return cursorShown_; }
    bool applicationCursorKeys() const { return applicationCursorKeys_; }

    void markCursorCellDirty() {
        int cy = constrain(cursorY_, 0, rows_ - 1);
        if (cols_ <= 0 || rows_ <= 0) return;
        if (cursorX_ >= 0 && cursorX_ < cols_) {
            buf_[cy * cols_ + cursorX_].dirty = true;
        }
        if (cursorX_ >= cols_) {
            buf_[cy * cols_ + (cols_ - 1)].dirty = true;
        }
    }

    void drawCursorOverlay(M5GFX &display) const {
        if (!cursorShown_) return;
        if (cols_ <= 0 || rows_ <= 0) return;
        int cw = display.fontWidth();
        int ch = display.fontHeight();
        if (cw < 1) cw = 6;
        if (ch < 4) ch = 8;
        int cy = constrain(cursorY_, 0, rows_ - 1);
        int py = cy * ch;
        if (cursorX_ >= cols_) {
            int px = (cols_ - 1) * cw;
            int vx = px + cw - 1;
            display.drawFastVLine(vx, py + 2, max(2, ch - 4), TFT_WHITE);
            return;
        }
        int cx = constrain(cursorX_, 0, cols_ - 1);
        int px = cx * cw;
        display.drawFastHLine(px + 1, py + ch - 2, max(2, cw - 2), TFT_WHITE);
    }

    int cursorCol() const { return cursorX_; }
    int cursorRow() const { return cursorY_; }

    void markDirtyForCursorPosition(int lx, int ly) {
        int cy = constrain(ly, 0, rows_ - 1);
        if (cols_ <= 0 || rows_ <= 0) return;
        if (lx >= 0 && lx < cols_) {
            buf_[cy * cols_ + lx].dirty = true;
        }
        if (lx >= cols_) {
            buf_[cy * cols_ + (cols_ - 1)].dirty = true;
        }
    }

    void noteCursorJump(int nx, int ny) {
        markDirtyForCursorPosition(cursorX_, cursorY_);
        cursorX_ = nx;
        cursorY_ = ny;
        markDirtyForCursorPosition(cursorX_, cursorY_);
        immediateRender_ = true;
    }

private:
    int cols_, rows_;
    Cell *buf_;
    int cursorX_, cursorY_;
    int scrollTop_, scrollBottom_;
    int savedCursorX_, savedCursorY_;
    bool needClear_;
    bool immediateRender_;
    uint16_t fgColor_, bgColor_;
    bool bold_;
    bool reverse_;
    bool lineDrawing_;
    bool cursorShown_;
    bool applicationCursorKeys_ = false;
    uint8_t utf8Buf_[4];
    int utf8Len_;

    enum EscapeState { NONE, ESC, CSI, OSC, OSC_ESC, CHARSET };
    EscapeState escapeState_ = NONE;
    String csiSeq_;
    String oscSeq_;

    // 将 UTF-8 字节转换为 Unicode 码点
    static uint32_t utf8ToCodepoint(const uint8_t* buf, int len, int& consumed) {
        if (len == 0) { consumed = 0; return 0; }
        uint32_t cp = 0;
        int need = 0;
        
        if ((buf[0] & 0x80) == 0) {
            need = 1; cp = buf[0];
        } else if ((buf[0] & 0xE0) == 0xC0) {
            need = 2; cp = (buf[0] & 0x1F) << 6;
        } else if ((buf[0] & 0xF0) == 0xE0) {
            need = 3; cp = (buf[0] & 0x0F) << 12;
        } else if ((buf[0] & 0xF8) == 0xF0) {
            need = 4; cp = (buf[0] & 0x07) << 18;
        } else {
            consumed = 1; return buf[0];
        }
        
        if (len < need) { consumed = 0; return 0; }
        
        if (need >= 2) cp |= (buf[1] & 0x3F) << ((need - 2) * 6);
        if (need >= 3) cp |= (buf[2] & 0x3F) << ((need - 3) * 6);
        if (need >= 4) cp |= (buf[3] & 0x3F) << ((need - 4) * 6);
        
        consumed = need;
        return cp;
    }

    void appendUtf8Byte(uint8_t b) {
        if (utf8Len_ >= 4) utf8Len_ = 0;
        utf8Buf_[utf8Len_++] = b;
        
        int consumed = 0;
        uint32_t cp = utf8ToCodepoint(utf8Buf_, utf8Len_, consumed);
        
        if (consumed == 0) return;  // 需要更多字节
        if (consumed == 1 && cp < 0x80) {
            // ASCII 字符
            utf8Len_ = 0;
            putChar(cp);
            return;
        }
        
        // 解码完成，处理 Unicode 字符
        int width = mk_wcwidth(cp);
        utf8Len_ = 0;
        
        // 获取当前颜色
        uint16_t fg = reverse_ ? bgColor_ : fgColor_;
        uint16_t bg = reverse_ ? fgColor_ : bgColor_;
        
        // 检查是否超出边界
        if (cursorX_ >= cols_) {
            cursorX_ = 0;
            lineFeed();
        }
        
        if (width == 2 && cursorX_ + 1 >= cols_) {
            // 双宽字符但只剩一格，移到下一行
            cursorX_ = 0;
            lineFeed();
        }
        
        Cell &cell = buf_[cursorY_ * cols_ + cursorX_];
        
        // 回退机制：如果字体不支持该字符，映射到 ASCII 替代
        uint32_t displayCp = cp;
        if (cp >= 0x2500 && cp <= 0x257F) {
            // 盒绘制字符 -> ASCII 替代
            displayCp = fallbackBoxChar(cp);
        }
        
        bool changed = (cell.ch != (char)displayCp || 
                        cell.width != width ||
                        cell.fg != fg || 
                        cell.bg != bg);
        if (!changed && width > 0 && consumed > 1) {
            for (int i = 0; i < consumed; i++) {
                if (cell.utf8[i] != utf8Buf_[i]) { changed = true; break; }
            }
        }
        
        if (changed) {
            cell.ch = (char)(displayCp & 0xFF);
            cell.width = width;
            cell.utf8Len = (displayCp > 0x7F) ? consumed : 0;
            for (int i = 0; i < consumed && i < 4; i++) {
                cell.utf8[i] = utf8Buf_[i];
            }
            cell.fg = fg;
            cell.bg = bg;
            cell.dirty = true;
        }
        
        // 标记第二个单元格为 width=0（对于双宽字符）
        if (width == 2 && cursorX_ + 1 < cols_) {
            Cell &cell2 = buf_[cursorY_ * cols_ + cursorX_ + 1];
            if (cell2.width != 0 || cell2.bg != bg) {
                cell2.width = 0;
                cell2.ch = 0;
                cell2.utf8Len = 0;
                cell2.fg = fg;
                cell2.bg = bg;
                cell2.dirty = true;
            }
            cursorX_ += 2;
        } else if (width == 0 || width == 1) {
            cursorX_++;
        } else {
            cursorX_++;  // 控制字符
        }
    }
    
    // 盒绘制字符 ASCII 回退
    static uint32_t fallbackBoxChar(uint32_t cp) {
        switch (cp) {
            // 水平线
            case 0x2500: case 0x2501: return '-';  // ─
            case 0x250C: case 0x250F: return '+';  // ┌
            case 0x2510: case 0x2513: return '+';  // ┐
            case 0x2514: case 0x2517: return '+';  // └
            case 0x2518: case 0x251B: return '+';  // ┘
            // 垂直线
            case 0x2502: case 0x2503: return '|';  // │
            // T 形
            case 0x251C: case 0x2523: return '+';  // ├
            case 0x2524: case 0x252B: return '+';  // ┤
            case 0x252C: case 0x2533: return '+';  // ┬
            case 0x2534: case 0x253B: return '+';  // ┴
            // 十字
            case 0x253C: case 0x254B: return '+';  // ┼
            // 其他常用
            case 0x2588: return '#';  // █
            case 0x2591: return '.';  // ░
            case 0x2592: return ':';  // ▒
            case 0x2593: return '#';  // ▓
            default: return '?';
        }
    }

    // DEC 线绘制字符映射
    static uint32_t mapDecLineDrawing(uint8_t c) {
        switch (c) {
            case 'q': return 0x2500;  // ─ horizontal
            case 'x': return 0x2502;  // │ vertical
            case 'k': return 0x2510;  // ┐ upper right
            case 'l': return 0x250C;  // ┌ upper left
            case 'm': return 0x2518;  // ┘ lower right
            case 'j': return 0x2514;  // └ lower left
            case 'u': return 0x252C;  // ┬ top T
            case 't': return 0x251C;  // ├ left T
            case 'w': return 0x2534;  // ┴ bottom T
            case 'v': return 0x253C;  // ┼ cross
            case 'n': return 0x2524;  // ┤ right T
            case '0': return 0x2591;  // ░ light shade
            case '1': return 0x2592;  // ▒ medium shade
            case '2': return 0x2593;  // ▓ dark shade
            case 'a': return 0x2594;  // ▔ upper 1/8
            case 'b': return 0x258F;  // ▏ left 1/8
            case '3': return 0x2581;  // ▁ lower 1/8
            case '4': return 0x258E;  // ▎ left 1/4
            case '5': return 0x258C;  // ▌ left 1/2
            case '6': return 0x258A;  // ▊ left 3/8
            case '7': return 0x2588;  // █ full block
            case '9': return 0x2586;  // ▆ left 3/4
            case '8': return 0x2584;  // ▄ lower 1/2
            case '`': return ' ';      // 空格
            default: return c;
        }
    }

    // 将 Unicode 码点编码为 UTF-8，返回字节数
    static int unicodeToUtf8(uint32_t cp, uint8_t* out) {
        if (cp <= 0x7F) {
            out[0] = (uint8_t)cp;
            return 1;
        } else if (cp <= 0x7FF) {
            out[0] = (uint8_t)(0xC0 | (cp >> 6));
            out[1] = (uint8_t)(0x80 | (cp & 0x3F));
            return 2;
        } else if (cp <= 0xFFFF) {
            out[0] = (uint8_t)(0xE0 | (cp >> 12));
            out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            out[2] = (uint8_t)(0x80 | (cp & 0x3F));
            return 3;
        } else {
            out[0] = (uint8_t)(0xF0 | (cp >> 18));
            out[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            out[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            out[3] = (uint8_t)(0x80 | (cp & 0x3F));
            return 4;
        }
    }

    void putChar(uint32_t c) {
        if (lineDrawing_ && c >= 0x20 && c <= 0x7E) {
            c = mapDecLineDrawing((uint8_t)c);
        }
        if (cursorX_ >= cols_) {
            cursorX_ = 0;
            lineFeed();
        }
        uint16_t fg = reverse_ ? bgColor_ : fgColor_;
        uint16_t bg = reverse_ ? fgColor_ : bgColor_;
        Cell &cell = buf_[cursorY_ * cols_ + cursorX_];
        
        // 检查是否需要更新单元格
        bool needsUpdate = (cell.ch != (char)(c & 0xFF)) || cell.width != 1 || 
                          cell.fg != fg || cell.bg != bg;
        
        if (c > 0x7F) {
            // Unicode 字符：转换为 UTF-8
            uint8_t newUtf8[4];
            int len = unicodeToUtf8(c, newUtf8);
            needsUpdate = needsUpdate || cell.utf8Len != len || 
                         memcmp(cell.utf8, newUtf8, len) != 0;
            cell.utf8Len = (uint8_t)len;
            memcpy(cell.utf8, newUtf8, len);
            cell.ch = (char)(c & 0xFF);  // 保留低字节用于比较
        } else {
            cell.ch = (char)c;
            cell.utf8Len = 0;
        }
        
        if (needsUpdate) {
            cell.width = 1;
            cell.fg = fg;
            cell.bg = bg;
            cell.dirty = true;
        }
        cursorX_++;
    }

    void blankCell(Cell &cell) {
        cell.ch = ' ';
        cell.width = 1;
        cell.utf8Len = 0;
        cell.fg = fgColor_;
        cell.bg = bgColor_;
        cell.dirty = true;
    }

    void eraseLine(int mode) {
        int y = cursorY_;
        if (mode == 2) {
            for (int x = 0; x < cols_; x++) {
                blankCell(buf_[y * cols_ + x]);
            }
            return;
        }
        int startX = 0, endX = cols_ - 1;
        if (mode == 0) { startX = cursorX_; }
        else if (mode == 1) { endX = cursorX_; }
        for (int x = startX; x <= endX; x++) {
            blankCell(buf_[y * cols_ + x]);
        }
    }

    void lineFeed() {
        if (cursorY_ == scrollBottom_) {
            int lineSize = cols_ * sizeof(Cell);
            memmove(&buf_[scrollTop_ * cols_], &buf_[(scrollTop_ + 1) * cols_],
                    (scrollBottom_ - scrollTop_) * lineSize);
            for (int y = scrollTop_; y < scrollBottom_; y++) {
                for (int x = 0; x < cols_; x++) {
                    buf_[y * cols_ + x].dirty = true;
                }
            }
            for (int x = 0; x < cols_; x++) {
                blankCell(buf_[scrollBottom_ * cols_ + x]);
            }
        } else {
            cursorY_++;
        }
        cursorX_ = 0;
    }

    void insertLine() {
        if (cursorY_ < scrollBottom_) {
            int lineSize = cols_ * sizeof(Cell);
            memmove(&buf_[(cursorY_ + 1) * cols_], &buf_[cursorY_ * cols_],
                    (scrollBottom_ - cursorY_) * lineSize);
            for (int x = 0; x < cols_; x++) {
                blankCell(buf_[cursorY_ * cols_ + x]);
            }
            for (int y = cursorY_; y <= scrollBottom_; y++) {
                for (int x = 0; x < cols_; x++) {
                    buf_[y * cols_ + x].dirty = true;
                }
            }
        }
    }

    void deleteLine() {
        if (cursorY_ <= scrollBottom_) {
            int lineSize = cols_ * sizeof(Cell);
            memmove(&buf_[cursorY_ * cols_], &buf_[(cursorY_ + 1) * cols_],
                    (scrollBottom_ - cursorY_) * lineSize);
            for (int x = 0; x < cols_; x++) {
                blankCell(buf_[scrollBottom_ * cols_ + x]);
            }
            for (int y = cursorY_; y <= scrollBottom_; y++) {
                for (int x = 0; x < cols_; x++) {
                    buf_[y * cols_ + x].dirty = true;
                }
            }
        }
    }

    void scrollUp(int n) {
        for (int i = 0; i < n; i++) {
            if (scrollTop_ < scrollBottom_) {
                int lineSize = cols_ * sizeof(Cell);
                memmove(&buf_[scrollTop_ * cols_], &buf_[(scrollTop_ + 1) * cols_],
                        (scrollBottom_ - scrollTop_) * lineSize);
                for (int x = 0; x < cols_; x++) {
                    blankCell(buf_[scrollBottom_ * cols_ + x]);
                }
                for (int y = scrollTop_; y <= scrollBottom_; y++) {
                    for (int x = 0; x < cols_; x++) {
                        buf_[y * cols_ + x].dirty = true;
                    }
                }
            }
        }
    }

    void scrollDown(int n) {
        for (int i = 0; i < n; i++) {
            if (scrollTop_ < scrollBottom_) {
                int lineSize = cols_ * sizeof(Cell);
                memmove(&buf_[(scrollTop_ + 1) * cols_], &buf_[scrollTop_ * cols_],
                        (scrollBottom_ - scrollTop_) * lineSize);
                for (int x = 0; x < cols_; x++) {
                    blankCell(buf_[scrollTop_ * cols_ + x]);
                }
                for (int y = scrollTop_; y <= scrollBottom_; y++) {
                    for (int x = 0; x < cols_; x++) {
                        buf_[y * cols_ + x].dirty = true;
                    }
                }
            }
        }
    }

    void parseCSIParams(int *params, int maxCount) {
        memset(params, 0, sizeof(int) * maxCount);
        String num = "";
        int idx = 0;
        for (char c : csiSeq_) {
            if (c >= '0' && c <= '9') {
                num += c;
            } else if (c == ';') {
                if (num.length() > 0 && idx < maxCount) {
                    params[idx++] = num.toInt();
                }
                num = "";
            }
        }
        if (num.length() > 0 && idx < maxCount) {
            params[idx] = num.toInt();
        }
    }

    uint16_t ansiColor16(int idx) const {
        static const uint16_t normal[8] = {
            TFT_BLACK, TFT_RED, TFT_GREEN, TFT_YELLOW,
            TFT_BLUE, TFT_MAGENTA, TFT_CYAN,
            M5Cardputer.Display.color565(180, 180, 180)
        };
        static const uint16_t bright[8] = {
            M5Cardputer.Display.color565(85, 85, 85),
            TFT_RED, TFT_GREEN, TFT_YELLOW,
            TFT_BLUE, TFT_MAGENTA, TFT_CYAN, TFT_WHITE
        };
        if (idx >= 0 && idx < 8) return normal[idx];
        if (idx >= 8 && idx < 16) return bright[idx - 8];
        return TFT_WHITE;
    }

    void eraseDisplayFromCursor(int mode) {
        if (mode == 0) {
            for (int y = cursorY_; y < rows_; y++) {
                int x0 = (y == cursorY_) ? cursorX_ : 0;
                for (int x = x0; x < cols_; x++) {
                    blankCell(buf_[y * cols_ + x]);
                }
            }
        } else if (mode == 1) {
            for (int y = 0; y <= cursorY_; y++) {
                int x1 = (y == cursorY_) ? cursorX_ : (cols_ - 1);
                for (int x = 0; x <= x1; x++) {
                    blankCell(buf_[y * cols_ + x]);
                }
            }
        }
    }

    void applySGR() {
        int codes[32];
        int n = 0;
        parseCSIIntList(csiSeq_, codes, 32, n);
        for (int i = 0; i < n;) {
            int p = codes[i];
            if (p == 0) {
                bold_ = false;
                reverse_ = false;
                fgColor_ = TFT_WHITE;
                bgColor_ = TFT_BLACK;
                i++;
                continue;
            }
            if (p == 1) {
                bold_ = true;
                i++;
                continue;
            }
            if (p == 7) {
                reverse_ = true;
                i++;
                continue;
            }
            if (p == 22) {
                bold_ = false;
                i++;
                continue;
            }
            if (p == 27) {
                reverse_ = false;
                i++;
                continue;
            }
            if (p == 39) {
                fgColor_ = TFT_WHITE;
                i++;
                continue;
            }
            if (p == 49) {
                bgColor_ = TFT_BLACK;
                i++;
                continue;
            }
            if (p >= 30 && p <= 37) {
                int base = p - 30;
                fgColor_ = ansiColor16(base + (bold_ ? 8 : 0));
                i++;
                continue;
            }
            if (p >= 40 && p <= 47) {
                bgColor_ = ansiColor16(p - 40);
                i++;
                continue;
            }
            if (p >= 90 && p <= 97) {
                fgColor_ = ansiColor16((p - 90) + 8);
                i++;
                continue;
            }
            if (p >= 100 && p <= 107) {
                bgColor_ = ansiColor16((p - 100) + 8);
                i++;
                continue;
            }
            if (p == 38 && (i + 2) < n && codes[i + 1] == 5) {
                fgColor_ = map256ColorToTft(codes[i + 2]);
                i += 3;
                continue;
            }
            if (p == 48 && (i + 2) < n && codes[i + 1] == 5) {
                bgColor_ = map256ColorToTft(codes[i + 2]);
                i += 3;
                continue;
            }
            if (p == 38 && (i + 4) < n && codes[i + 1] == 2) {
                int r = codes[i + 2];
                int g = codes[i + 3];
                int b = codes[i + 4];
                fgColor_ = M5Cardputer.Display.color565(
                    (uint8_t)constrain(r, 0, 255),
                    (uint8_t)constrain(g, 0, 255),
                    (uint8_t)constrain(b, 0, 255));
                i += 5;
                continue;
            }
            if (p == 48 && (i + 4) < n && codes[i + 1] == 2) {
                int r = codes[i + 2];
                int g = codes[i + 3];
                int b = codes[i + 4];
                bgColor_ = M5Cardputer.Display.color565(
                    (uint8_t)constrain(r, 0, 255),
                    (uint8_t)constrain(g, 0, 255),
                    (uint8_t)constrain(b, 0, 255));
                i += 5;
                continue;
            }
            i++;
        }
    }

    void handleCSI(char cmd) {
        int params[4] = {0};
        bool hasQuestion = (csiSeq_.length() > 0 && csiSeq_[0] == '?');
#if KBD_DEBUG >= 2
        if (g_lastArrowKeyMs > 0 && millis() - g_lastArrowKeyMs < 500) {
            Serial.printf("[CSI] ESC[%s%c cursorX=%d Y=%d\n",
                csiSeq_.c_str(), cmd, cursorX_, cursorY_);
        }
#endif

        // 窗口操作 (t 结尾) 直接忽略
        if (cmd == 't') return;

        // 带 '?' 的私有模式
        if (hasQuestion) {
            if (cmd == 'h' || cmd == 'l') {
                int modes[8] = {0};
                int count = 0;
                parseCSIIntList(csiSeq_, modes, 8, count);
                for (int i = 0; i < count; i++) {
                    if (modes[i] == 1) {
                        // DECCKM：应用光标模式下方向键应发送 ESC O A/B/C/D。
                        applicationCursorKeys_ = (cmd == 'h');
                    } else if (modes[i] == 1049 || modes[i] == 47) {
                        // 进入/退出备用屏幕：重置整个终端状态，并立即清屏
                        needClear_ = true;
                        immediateRender_ = true;
                        reset();
                    } else if (modes[i] == 25) {
                        // DECTCEM：vim 等会发 ?25l 隐藏光标、?25h 显示
                        cursorShown_ = (cmd == 'h');
                        immediateRender_ = true;
                        markCursorCellDirty();
                    }
                }
            }
            return;
        }

        // 忽略插入/替换模式 (ESC[4l, ESC[4h)
        if (csiSeq_ == "4" && (cmd == 'l' || cmd == 'h')) return;

        // 标准 CSI
        switch (cmd) {
            case 'K': {
                parseCSIParams(params, 1);
                eraseLine(params[0]);
                break;
            }
            case 'X': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                for (int i = 0; i < n && (cursorX_ + i) < cols_; i++) {
                    blankCell(buf_[cursorY_ * cols_ + cursorX_ + i]);
                }
                break;
            }
            case 'J': {
                parseCSIParams(params, 1);
                int mode = params[0];
                if (mode == 0 || mode == 1) {
                    eraseDisplayFromCursor(mode);
                } else if (mode == 2) {
                    needClear_ = true;
                    immediateRender_ = true;
                    reset();
                }
                break;
            }
            case 'H': case 'f': {
                parseCSIParams(params, 2);
                int row = (params[0] > 0) ? params[0] : 1;
                int col = (params[1] > 0) ? params[1] : 1;
                noteCursorJump(
                    constrain(col - 1, 0, cols_ - 1),
                    constrain(row - 1, 0, rows_ - 1));
                break;
            }
            case 'd': {
                parseCSIParams(params, 1);
                int row = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(cursorX_, constrain(row - 1, 0, rows_ - 1));
                break;
            }
            case 'G': {
                parseCSIParams(params, 1);
                int col = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(constrain(col - 1, 0, cols_ - 1), cursorY_);
                break;
            }
            case 'A': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(cursorX_, max(cursorY_ - n, scrollTop_));
                break;
            }
            case 'B': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(cursorX_, min(cursorY_ + n, scrollBottom_));
                break;
            }
            case 'C': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(min(cursorX_ + n, cols_ - 1), cursorY_);
                break;
            }
            case 'D': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                noteCursorJump(max(cursorX_ - n, 0), cursorY_);
                break;
            }
            case 'L': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                for (int i = 0; i < n; i++) insertLine();
                break;
            }
            case 'M': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                for (int i = 0; i < n; i++) deleteLine();
                break;
            }
            case 'S': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                scrollUp(n);
                break;
            }
            case 'T': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                scrollDown(n);
                break;
            }
            case 'P': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                for (int x = cursorX_; x < cols_ - n; x++) {
                    buf_[cursorY_ * cols_ + x] = buf_[cursorY_ * cols_ + x + n];
                    buf_[cursorY_ * cols_ + x].dirty = true;
                }
                for (int x = cols_ - n; x < cols_; x++) {
                    blankCell(buf_[cursorY_ * cols_ + x]);
                }
                break;
            }
            case '@': {
                parseCSIParams(params, 1);
                int n = (params[0] > 0) ? params[0] : 1;
                for (int x = cols_ - 1; x >= cursorX_ + n; x--) {
                    buf_[cursorY_ * cols_ + x] = buf_[cursorY_ * cols_ + x - n];
                    buf_[cursorY_ * cols_ + x].dirty = true;
                }
                for (int x = cursorX_; x < cursorX_ + n && x < cols_; x++) {
                    blankCell(buf_[cursorY_ * cols_ + x]);
                }
                break;
            }
            case 'r': {
                parseCSIParams(params, 2);
                int top = (params[0] > 0) ? params[0] - 1 : 0;
                int bottom = (params[1] > 0) ? params[1] - 1 : rows_ - 1;
                scrollTop_ = constrain(top, 0, rows_ - 1);
                scrollBottom_ = constrain(bottom, 0, rows_ - 1);
                cursorY_ = scrollTop_;
                cursorX_ = 0;
                break;
            }
            case 'm': {
                applySGR();
                break;
            }
            default: {
                if (!hasQuestion) {
                    Serial.print("UNKNOWN CSI: ESC[");
                    Serial.print(csiSeq_);
                    Serial.print(cmd);
                    Serial.println();
                }
                break;
            }
        }
    }

    void handleOSC() { /* 忽略 OSC */ }
};

// ---------- 用户输入函数 ----------
String readUserInput(bool isYesNoInput = false) {
    String input = "";
    bool inputComplete = false;

    int fw = M5Cardputer.Display.fontWidth();
    if (fw < 1) fw = 6;
    int fh = M5Cardputer.Display.fontHeight();
    if (fh < 8) fh = 8;

    int caretX = M5Cardputer.Display.getCursorX();
    int caretY = M5Cardputer.Display.getCursorY();
    unsigned long lastBlinkSlice = (unsigned long)-1;

    auto eraseCaretLine = [&]() {
        M5Cardputer.Display.drawFastHLine(caretX + 1, caretY + fh - 2, max(2, fw - 2), BGCOLOR);
    };
    auto showCaret = [&]() {
        eraseCaretLine();
        M5Cardputer.Display.drawFastHLine(caretX + 1, caretY + fh - 2, max(2, fw - 2), FGCOLOR);
    };

    showCaret();
    uint64_t previousKeyMask = currentKeyboardMask();

    while (!inputComplete) {
        M5Cardputer.update();

        unsigned long slice = millis() / 500;
        if (slice != lastBlinkSlice) {
            lastBlinkSlice = slice;
            eraseCaretLine();
            if ((slice & 1UL) == 0UL) {
                showCaret();
            }
        }

        uint64_t keyMask = currentKeyboardMask();
        if (keyMask != previousKeyMask) {
            bool hasNewKey = (keyMask & ~previousKeyMask) != 0;
            previousKeyMask = keyMask;
            if (hasNewKey) {
                Keyboard_Class::KeysState status = M5Cardputer.Keyboard.keysState();
                eraseCaretLine();

                for (auto i : status.word) {
                    input += i;
                    M5Cardputer.Display.print(i);
                }
                if (status.del && !input.isEmpty()) {
                    input.remove(input.length() - 1);
                    int cx = M5Cardputer.Display.getCursorX();
                    int cy = M5Cardputer.Display.getCursorY();
                    M5Cardputer.Display.setCursor(cx - fw, cy);
                    M5Cardputer.Display.print(" ");
                    M5Cardputer.Display.setCursor(cx - fw, cy);
                }
                if (status.enter || (isYesNoInput && (input == "Y" || input == "y" || input == "N" || input == "n"))) {
                    inputComplete = true;
                }

                caretX = M5Cardputer.Display.getCursorX();
                caretY = M5Cardputer.Display.getCursorY();
                slice = millis() / 500;
                lastBlinkSlice = slice;
                eraseCaretLine();
                if ((slice & 1UL) == 0UL) {
                    showCaret();
                }
            }
        }
    }

    eraseCaretLine();
    return input;
}

void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);
    M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setTextSize(1);
    lineHeight = M5Cardputer.Display.fontHeight();
    if (lineHeight < 8) lineHeight = 8;

    Serial.begin(115200);
    delay(200);
    M5Cardputer.Display.println("SSH Client v5.9");

    g_sdAvailable = SD.begin(SS) && SD.cardType() != CARD_NONE;
    if (!g_sdAvailable) {
        M5Cardputer.Display.println("No SD card. Manual setup mode.");
    }

    // ================== WiFi 设置 ==================
    bool wifiLoaded = false;
    if (g_sdAvailable) {
        M5Cardputer.Display.print("\nUse saved WiFi? (Y/N): ");
        String useWiFi = readUserInput(true);
        if (useWiFi.equalsIgnoreCase("Y")) {
            if (loadWiFiCredentials(ssid, password)) {
                M5Cardputer.Display.println("\nWiFi credentials loaded.");
                wifiLoaded = true;
            } else {
                M5Cardputer.Display.println("\nLoad failed.");
            }
        }
    }
    if (!wifiLoaded) {
        M5Cardputer.Display.print("\nSSID: ");
        ssid = readUserInput();
        M5Cardputer.Display.print("Password: ");
        password = readUserInput();
        if (g_sdAvailable) {
            M5Cardputer.Display.print("\nSave WiFi? (Y/N): ");
            if (readUserInput(true).equalsIgnoreCase("Y")) {
                saveWiFiCredentials(ssid.c_str(), password.c_str());
            }
        }
    }

    WiFi.begin(ssid.c_str(), password.c_str());
    while (WiFi.status() != WL_CONNECTED) delay(500);
    M5Cardputer.Display.println("\nWiFi connected!");

    // ================== SSH 设置 ==================
    bool sshLoaded = false;
    if (g_sdAvailable) {
        M5Cardputer.Display.print("\nUse saved SSH? (Y/N): ");
        String useSSH = readUserInput(true);
        if (useSSH.equalsIgnoreCase("Y")) {
            if (loadSSHCredentials(ssh_host, ssh_user, ssh_password)) {
                M5Cardputer.Display.println("\nSSH credentials loaded.");
                sshLoaded = true;
            } else {
                M5Cardputer.Display.println("\nLoad failed.");
            }
        }
    }
    if (!sshLoaded) {
        M5Cardputer.Display.print("\nHost: ");
        ssh_host = readUserInput();
        M5Cardputer.Display.print("User: ");
        ssh_user = readUserInput();
        M5Cardputer.Display.print("Password: ");
        ssh_password = readUserInput();
        if (g_sdAvailable) {
            M5Cardputer.Display.print("\nSave SSH? (Y/N): ");
            if (readUserInput(true).equalsIgnoreCase("Y")) {
                saveSSHCredentials(ssh_host.c_str(), ssh_user.c_str(), ssh_password.c_str());
            }
        }
    }

    g_sshSessionOwnsM5 = true;
    xTaskCreatePinnedToCore(sshTask, "SSH Task", 20000, NULL, 1, NULL, 1);
}

void loop() {
    if (!g_sshSessionOwnsM5) {
        M5Cardputer.update();
    } else {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// ================== SSH 连接函数 ==================
ssh_session connect_ssh(const char *host, const char *user, int verbosity) {
    ssh_session session = ssh_new();
    if (!session) {
        Serial.println("[SSH] Failed to create session");
        return NULL;
    }
    ssh_options_set(session, SSH_OPTIONS_HOST, host);
    ssh_options_set(session, SSH_OPTIONS_USER, user);
    ssh_options_set(session, SSH_OPTIONS_LOG_VERBOSITY, &verbosity);
    
    Serial.printf("[SSH] Connecting to %s@%s...\n", user, host);
    
    if (ssh_connect(session) != SSH_OK) {
        const char* err = ssh_get_error(session);
        int errcode = ssh_get_error_code(session);
        Serial.printf("[SSH] Connection failed!\n");
        Serial.printf("[SSH] Error: %s\n", err);
        Serial.printf("[SSH] Error code: %d\n", errcode);
        ssh_free(session);
        return NULL;
    }
    
    Serial.println("[SSH] Connected successfully!");
    return session;
}

int authenticate_console(ssh_session session, const char *password) {
    Serial.println("[SSH] Authenticating...");
    int result = ssh_userauth_password(session, NULL, password);
    if (result != SSH_AUTH_SUCCESS) {
        const char* err = ssh_get_error(session);
        int errcode = ssh_get_error_code(session);
        Serial.printf("[SSH] Auth failed!\n");
        Serial.printf("[SSH] Error: %s\n", err);
        Serial.printf("[SSH] Error code: %d\n", errcode);
    } else {
        Serial.println("[SSH] Authenticated successfully!");
    }
    return result;
}

// ================== SSH 任务 ==================
void sshTask(void *pvParameters) {
    // 0 == SSH_LOG_NOLOG：避免协议级日志刷屏
    ssh_session session = connect_ssh(ssh_host.c_str(), ssh_user.c_str(), 0);
    if (!session) {
        M5Cardputer.Display.println("\nSSH connect failed.");
        g_sshSessionOwnsM5 = false;
        vTaskDelete(NULL);
        return;
    }
    M5Cardputer.Display.println("\nSSH connected.");

    if (authenticate_console(session, ssh_password.c_str()) != SSH_OK) {
        M5Cardputer.Display.println("\nAuth failed.");
        ssh_disconnect(session);
        ssh_free(session);
        g_sshSessionOwnsM5 = false;
        vTaskDelete(NULL);
        return;
    }
    M5Cardputer.Display.println("Auth OK.");

    ssh_channel channel = ssh_channel_new(session);
    if (!channel) {
        Serial.println("[SSH] Failed to create channel");
        M5Cardputer.Display.println("\nChannel create error.");
        ssh_disconnect(session);
        ssh_free(session);
        g_sshSessionOwnsM5 = false;
        vTaskDelete(NULL);
        return;
    }
    
    Serial.println("[SSH] Opening channel...");
    if (ssh_channel_open_session(channel) != SSH_OK) {
        const char* err = ssh_get_error(session);
        Serial.printf("[SSH] Channel open failed: %s\n", err);
        M5Cardputer.Display.println("\nChannel error.");
        ssh_disconnect(session);
        ssh_free(session);
        g_sshSessionOwnsM5 = false;
        vTaskDelete(NULL);
        return;
    }
    Serial.println("[SSH] Channel opened!");

    // 计算实际终端尺寸
    int charWidth = M5Cardputer.Display.fontWidth();
    int charHeight = M5Cardputer.Display.fontHeight();
    int cols = M5Cardputer.Display.width() / charWidth;
    int rows = M5Cardputer.Display.height() / charHeight;

    // 协商 TERM：htop 等 TUI 优先 xterm-256color / xterm
    const char* termCandidates[] = { "xterm-256color", "xterm", "linux", "ansi" };
    const char* termUsed = "unknown";
    int pty_rc = SSH_ERROR;
    bool needsSttyResize = false;
    for (size_t ti = 0; ti < sizeof(termCandidates) / sizeof(termCandidates[0]); ti++) {
        pty_rc = ssh_channel_request_pty_size(channel, termCandidates[ti], cols, rows);
        if (pty_rc == SSH_OK) {
            termUsed = termCandidates[ti];
            Serial.printf("[SSH] PTY allocated: %s %dx%d\n", termUsed, cols, rows);
            break;
        }
    }
#if KBD_DEBUG
    Serial.printf("[SSH PTY] TERM=%s cols=%d rows=%d\n", termUsed, cols, rows);
#endif
    if (pty_rc != SSH_OK) {
        Serial.println("[SSH] PTY request failed, trying without size...");
        if (ssh_channel_request_pty(channel) != SSH_OK) {
            const char* err = ssh_get_error(session);
            Serial.printf("[SSH] PTY request failed: %s\n", err);
            M5Cardputer.Display.println("\nPTY error.");
            ssh_channel_close(channel); ssh_channel_free(channel);
            ssh_disconnect(session); ssh_free(session);
            g_sshSessionOwnsM5 = false;
            vTaskDelete(NULL);
            return;
        }
        needsSttyResize = true;
    }

    if (ssh_channel_request_shell(channel) != SSH_OK) {
        M5Cardputer.Display.println("\nShell error.");
        ssh_channel_close(channel); ssh_channel_free(channel);
        ssh_disconnect(session); ssh_free(session);
        g_sshSessionOwnsM5 = false;
        vTaskDelete(NULL);
        return;
    }

    if (needsSttyResize) {
        String sttyCmd = "stty cols " + String(cols) + " rows " + String(rows) + "\r";
        sshWriteBytes(channel, sttyCmd.c_str(), sttyCmd.length());
    }

    ssh_channel_set_blocking(channel, 0);

    Terminal term(cols, rows);
    M5Cardputer.Display.clear();
    term.reset();

    unsigned long lastRenderTime = 0;
    const unsigned long renderInterval = 33; // 30fps
    unsigned long lastBlinkSlice = (unsigned long)-1;
    int prevCursorCol = -1;
    int prevCursorRow = -1;
    uint64_t previousKeyMask = 0;
    unsigned long nextKeyRepeatMs = 0;
    const unsigned long keyRepeatDelayMs = 450;
    const unsigned long keyRepeatIntervalMs = 80;

    while (true) {
        M5Cardputer.update();

        // 比较实际按键集合，避免 isChange() 只比较按键数量造成漏键。
        uint64_t keyMask = currentKeyboardMask();
        unsigned long keyNow = millis();
        if (keyMask != previousKeyMask) {
            bool hasNewKey = (keyMask & ~previousKeyMask) != 0;
            if (hasNewKey) {
                Keyboard_Class::KeysState status = M5Cardputer.Keyboard.keysState();
                sendKeyboardToSsh(channel, status, term.applicationCursorKeys());
                nextKeyRepeatMs = keyNow + keyRepeatDelayMs;
            } else {
                nextKeyRepeatMs = 0;
            }
            previousKeyMask = keyMask;
        } else if (keyMask != 0 && nextKeyRepeatMs != 0 &&
                   (long)(keyNow - nextKeyRepeatMs) >= 0) {
            Keyboard_Class::KeysState status = M5Cardputer.Keyboard.keysState();
            sendKeyboardToSsh(channel, status, term.applicationCursorKeys());
            nextKeyRepeatMs = keyNow + keyRepeatIntervalMs;
        }

        // 接收数据
        char buf[256];
        int n = ssh_channel_read_nonblocking(channel, buf, sizeof(buf), 0);
        if (n > 0) {
#if KBD_DEBUG >= 2
            // 调试：打印前20个收到的字节
            Serial.printf("[RECV %dB]", n);
            for (int i = 0; i < min(n, 20); i++) {
                unsigned char c = (unsigned char)buf[i];
                if (c >= 32 && c < 127) Serial.print((char)c);
                else Serial.printf("\\x%02X", c);
            }
            if (n > 20) Serial.print("...");
            Serial.println();
#endif
            for (int i = 0; i < n; i++) {
                term.processByte(buf[i]);
            }
#if KBD_DEBUG
            // 方向键发送后 1000ms 内的 SSH 返回数据打印出来
            if (g_lastArrowKeyMs > 0 && millis() - g_lastArrowKeyMs < 1000) {
                g_debugRecvCount += n;
                Serial.printf("[SSH RECV #%d %dB]", g_debugRecvCount, n);
                for (int i = 0; i < n; i++) {
                    unsigned char c = (unsigned char)buf[i];
                    if (c < 32 || c == 127) {
                        Serial.printf(" \\x%02X", c);
                    } else if (c < 127) {
                        Serial.printf(" %c", c);
                    } else {
                        Serial.printf(" \\x%02X", c);
                    }
                }
                Serial.println();
            }
#endif
        }

        // 渲染 + 闪烁光标（仅重绘光标格，不整屏刷新）
        unsigned long now = millis();
        unsigned long blinkSlice = now / 500;
        bool blinkChanged = (blinkSlice != lastBlinkSlice);
        bool blinkOn = ((blinkSlice & 1UL) == 0UL);

        bool shouldRender = false;
        if (term.needsImmediateRender()) {
            shouldRender = true;
            term.clearImmediateRender();
        } else if (now - lastRenderTime >= renderInterval) {
            shouldRender = true;
        } else if (blinkChanged) {
            shouldRender = true;
        }

        if (shouldRender) {
            int cc = term.cursorCol();
            int cr = term.cursorRow();
            bool cursorMoved = (prevCursorCol >= 0 &&
                (cc != prevCursorCol || cr != prevCursorRow));

            if (cursorMoved) {
                term.markDirtyForCursorPosition(prevCursorCol, prevCursorRow);
            }
            if (blinkChanged || cursorMoved) {
                term.markDirtyForCursorPosition(cc, cr);
            }

            term.render(M5Cardputer.Display);

            if (term.cursorShown() && blinkOn) {
                term.drawCursorOverlay(M5Cardputer.Display);
            }

            prevCursorCol = cc;
            prevCursorRow = cr;
            lastBlinkSlice = blinkSlice;
            lastRenderTime = now;
        }

        if (n < 0 || ssh_channel_is_closed(channel)) break;
        if (n == 0) vTaskDelay(1);
    }

    g_sshSessionOwnsM5 = false;
    ssh_channel_close(channel);
    ssh_channel_free(channel);
    ssh_disconnect(session);
    ssh_free(session);
    vTaskDelete(NULL);
}

// ================== 文件操作 ==================
void saveWiFiCredentials(const char* ssid, const char* password) {
    if (!g_sdAvailable) return;
    File f = SD.open(WIFI_CRED_FILE, FILE_WRITE);
    if (f) {
        f.println(ssid);
        f.print(password);
        f.close();
    }
}

bool loadWiFiCredentials(String& ssid, String& password) {
    if (!g_sdAvailable) return false;
    File f = SD.open(WIFI_CRED_FILE, FILE_READ);
    if (!f) return false;
    ssid = f.readStringUntil('\n');
    password = f.readStringUntil('\n');
    ssid.trim();
    password.trim();
    f.close();
    return true;
}

void saveSSHCredentials(const char* host, const char* user, const char* password) {
    if (!g_sdAvailable) return;
    File f = SD.open(SSH_CRED_FILE, FILE_WRITE);
    if (f) {
        f.println(host);
        f.println(user);
        f.print(password);
        f.close();
    }
}

bool loadSSHCredentials(String& host, String& user, String& password) {
    if (!g_sdAvailable) return false;
    File f = SD.open(SSH_CRED_FILE, FILE_READ);
    if (!f) return false;
    host = f.readStringUntil('\n');
    user = f.readStringUntil('\n');
    password = f.readStringUntil('\n');
    host.trim();
    user.trim();
    password.trim();
    f.close();
    return true;
}
