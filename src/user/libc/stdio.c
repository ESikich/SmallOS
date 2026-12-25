#define USER_LIB_NO_STRING_IMPL
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "signal.h"
#include "dlfcn.h"
#include "errno.h"
#include "stdint.h"
#include "user_lib.h"

static FILE s_stdin = { 0, 1, 0, 1, 0, 0, 0, 0 };
static FILE s_stdout = { 1, 0, 1, 1, 0, 0, 0, 0 };
static FILE s_stderr = { 2, 0, 1, 1, 0, 0, 0, 0 };

FILE* stdin = &s_stdin;
FILE* stdout = &s_stdout;
FILE* stderr = &s_stderr;

static int mode_allows_read(const char* mode) {
    return mode && (strchr(mode, 'r') || strchr(mode, '+'));
}

static int mode_allows_write(const char* mode) {
    return mode && (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+'));
}

static int mode_to_open_mode(const char* mode, uint32_t* out) {
    uint32_t flags;

    if (!mode || !out) return 0;

    if (mode[0] == 'r') {
        flags = SYS_OPEN_MODE_READ;
    } else if (mode[0] == 'w') {
        flags = SYS_OPEN_MODE_WRITE | SYS_OPEN_MODE_CREATE | SYS_OPEN_MODE_TRUNC;
    } else if (mode[0] == 'a') {
        flags = SYS_OPEN_MODE_WRITE | SYS_OPEN_MODE_CREATE | SYS_OPEN_MODE_APPEND;
    } else {
        return 0;
    }

    if (strchr(mode, '+')) {
        flags |= SYS_OPEN_MODE_READ | SYS_OPEN_MODE_WRITE;
    }

    *out = flags;
    return 1;
}

static void stdio_set_errno_from_raw(int raw) {
    if (raw < 0) {
        errno = -raw;
    }
}

static int fd_from_mode(const char* mode, const char* path) {
    uint32_t flags = 0;
    int fd;
    if (!mode_to_open_mode(mode, &flags)) {
        errno = EINVAL;
        return -1;
    }
    fd = sys_open_mode(path, flags);
    if (fd < 0) stdio_set_errno_from_raw(fd);
    return fd;
}

static int stream_fail(FILE* stream, int err) {
    if (stream) stream->error = 1;
    if (err) errno = err;
    return -1;
}

static FILE* file_from_fd(int fd, const char* mode) {
    if (fd < 0) return 0;
    if (!mode_allows_read(mode) && !mode_allows_write(mode)) {
        errno = EINVAL;
        return 0;
    }
    FILE* f = (FILE*)malloc(sizeof(FILE));
    if (!f) {
        errno = ENOMEM;
        sys_close(fd);
        return 0;
    }
    f->fd = fd;
    f->readable = mode_allows_read(mode);
    f->writable = mode_allows_write(mode);
    f->is_console = 0;
    f->has_unget = 0;
    f->unget_ch = 0;
    f->eof = 0;
    f->error = 0;
    return f;
}

static FILE* console_stream(FILE* base, int fd) {
    base->fd = fd;
    base->readable = (fd == 0);
    base->writable = (fd != 0);
    base->is_console = 1;
    base->has_unget = 0;
    base->unget_ch = 0;
    base->eof = 0;
    base->error = 0;
    return base;
}

static int stream_write_raw(FILE* stream, const void* ptr, size_t size) {
    int r;
    if (!stream || !stream->writable) return stream_fail(stream, EBADF);
    r = u_writefd(stream->fd, (const char*)ptr, (uint32_t)size);
    if (r < 0) {
        stdio_set_errno_from_raw(r);
        stream_fail(stream, errno ? errno : EIO);
    }
    return r;
}

static int stream_read_raw(FILE* stream, void* ptr, size_t size) {
    int r;
    if (!stream || !stream->readable) return stream_fail(stream, EBADF);
    r = sys_fread(stream->fd, (char*)ptr, (uint32_t)size);
    if (r < 0) {
        stdio_set_errno_from_raw(r);
        stream_fail(stream, errno ? errno : EIO);
    } else if (r == 0 && size > 0) {
        stream->eof = 1;
    }
    return r;
}

FILE* fopen(const char* path, const char* mode) {
    return file_from_fd(fd_from_mode(mode, path), mode);
}

FILE* fdopen(int fildes, const char* mode) {
    return file_from_fd(fildes, mode);
}

FILE* freopen(const char* path, const char* mode, FILE* stream) {
    if (!stream) return 0;
    if (stream->fd >= 0 && !stream->is_console) {
        sys_close(stream->fd);
    }
    stream->fd = fd_from_mode(mode, path);
    stream->readable = mode_allows_read(mode);
    stream->writable = mode_allows_write(mode);
    stream->is_console = 0;
    stream->has_unget = 0;
    stream->unget_ch = 0;
    stream->eof = 0;
    stream->error = 0;
    return stream->fd < 0 ? 0 : stream;
}

FILE* popen(const char* command, const char* type) {
    (void)command;
    (void)type;
    errno = ENOSYS;
    return 0;
}

int pclose(FILE* stream) {
    (void)stream;
    errno = ENOSYS;
    return -1;
}

int fclose(FILE* stream) {
    if (!stream) return -1;
    if (stream->is_console) return 0;
    if (fflush(stream) < 0) {
        int saved = errno;
        sys_close(stream->fd);
        free(stream);
        errno = saved;
        return -1;
    }
    int r = sys_close(stream->fd);
    stdio_set_errno_from_raw(r);
    free(stream);
    return r;
}

size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream) {
    size_t want = size * nmemb;
    if (want == 0) return 0;
    int r = stream_read_raw(stream, ptr, want);
    if (r < 0) return 0;
    return (size_t)r / size;
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream) {
    size_t want = size * nmemb;
    if (want == 0) return 0;
    int r = stream_write_raw(stream, ptr, want);
    if (r < 0) return 0;
    if ((size_t)r < want && stream) stream->error = 1;
    return (size_t)r / size;
}

int fgetc(FILE* stream) {
    unsigned char ch = 0;
    if (!stream) return EOF;
    if (stream->has_unget) {
        stream->has_unget = 0;
        return stream->unget_ch;
    }
    if (stream_read_raw(stream, &ch, 1) != 1) return EOF;
    return (int)ch;
}

int fgetc_unlocked(FILE* stream) {
    return fgetc(stream);
}

char* fgets(char* s, int size, FILE* stream) {
    if (!s || size <= 0 || !stream) return 0;
    int i = 0;
    while (i < size - 1) {
        int c = fgetc(stream);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return 0;
    s[i] = '\0';
    return s;
}

char* fgets_unlocked(char* s, int size, FILE* stream) {
    return fgets(s, size, stream);
}

int getc(FILE* stream) {
    return fgetc(stream);
}

int getc_unlocked(FILE* stream) {
    return getc(stream);
}

int getchar(void) {
    return fgetc(stdin);
}

int getchar_unlocked(void) {
    return getchar();
}

char* gets(char* s) {
    if (!s) return 0;
    int i = 0;
    while (1) {
        int c = getchar();
        if (c == EOF || c == '\n') break;
        s[i++] = (char)c;
    }
    s[i] = '\0';
    return s;
}

int ungetc(int c, FILE* stream) {
    if (!stream || c == EOF) return EOF;
    stream->has_unget = 1;
    stream->unget_ch = c & 0xFF;
    stream->eof = 0;
    return c;
}

int fflush(FILE* stream) {
    int r;
    if (!stream) return 0;
    if (!stream->writable) return 0;
    if (stream->is_console) return 0;
    r = sys_fsync(stream->fd);
    if (r < 0) {
        stdio_set_errno_from_raw(r);
        return stream_fail(stream, errno ? errno : EBADF);
    }
    return 0;
}

int fflush_unlocked(FILE* stream) {
    return fflush(stream);
}

int feof(FILE* stream) {
    return stream ? stream->eof : 0;
}

int feof_unlocked(FILE* stream) {
    return feof(stream);
}

int ferror(FILE* stream) {
    return stream ? stream->error : 0;
}

int ferror_unlocked(FILE* stream) {
    return ferror(stream);
}

void clearerr(FILE* stream) {
    if (!stream) return;
    stream->eof = 0;
    stream->error = 0;
}

int fputc(int c, FILE* stream) {
    unsigned char ch = (unsigned char)c;
    if (stream_write_raw(stream, &ch, 1) != 1) return EOF;
    return c;
}

int fputc_unlocked(int c, FILE* stream) {
    return fputc(c, stream);
}

int fputs(const char* s, FILE* stream) {
    size_t len = strlen(s);
    return stream_write_raw(stream, s, len) == (int)len ? 0 : EOF;
}

int fputs_unlocked(const char* s, FILE* stream) {
    return fputs(s, stream);
}

int fseek(FILE* stream, long offset, int whence) {
    if (!stream || stream->is_console) return -1;
    int r = sys_lseek(stream->fd, (int)offset, whence);
    if (r < 0) {
        stdio_set_errno_from_raw(r);
        stream->error = 1;
        return -1;
    } else {
        stream->eof = 0;
    }
    return 0;
}

long ftell(FILE* stream) {
    if (!stream || stream->is_console) return -1;
    int r = sys_lseek(stream->fd, 0, SEEK_CUR);
    if (r < 0) {
        stdio_set_errno_from_raw(r);
        stream->error = 1;
    }
    return (long)r;
}

int fseeko(FILE* stream, off_t offset, int whence) {
    return fseek(stream, (long)offset, whence);
}

off_t ftello(FILE* stream) {
    return (off_t)ftell(stream);
}

int fileno(FILE* stream) {
    if (!stream) {
        errno = EINVAL;
        return -1;
    }
    return stream->fd;
}

int fileno_unlocked(FILE* stream) {
    return fileno(stream);
}

int putc_unlocked(int c, FILE* stream) {
    return putc(c, stream);
}

int putchar(int c) {
    sys_putc((char)c);
    return c;
}

int putchar_unlocked(int c) {
    return putchar(c);
}

int puts(const char* s) {
    u_puts(s);
    sys_putc('\n');
    return 0;
}

ssize_t getline(char** lineptr, size_t* n, FILE* stream) {
    char* line;
    size_t cap;
    size_t len = 0;
    int ch;

    if (!lineptr || !n || !stream) {
        errno = EINVAL;
        return -1;
    }

    line = *lineptr;
    cap = *n;
    if (!line || cap == 0u) {
        cap = 128u;
        line = (char*)malloc(cap);
        if (!line) {
            errno = ENOMEM;
            return -1;
        }
    }

    while ((ch = fgetc(stream)) != EOF) {
        if (len + 1u >= cap) {
            size_t next_cap = cap + cap / 2u + 32u;
            char* next = (char*)realloc(line, next_cap);
            if (!next) {
                if (!*lineptr) free(line);
                errno = ENOMEM;
                return -1;
            }
            line = next;
            cap = next_cap;
        }
        line[len++] = (char)ch;
        if (ch == '\n') break;
    }

    if (len == 0u) {
        if (!*lineptr) free(line);
        return -1;
    }

    line[len] = '\0';
    *lineptr = line;
    *n = cap;
    return (ssize_t)len;
}

static void append_char(char** out, size_t* left, char c, size_t* count) {
    if (*left > 1) {
        **out = c;
        (*out)++;
        (*left)--;
    }
    (*count)++;
}

static void append_str(char** out, size_t* left, const char* s, size_t* count) {
    if (!s) s = "(null)";
    while (*s) {
        append_char(out, left, *s++, count);
    }
}

static void append_repeat(char** out, size_t* left, char c, int n, size_t* count) {
    while (n-- > 0) {
        append_char(out, left, c, count);
    }
}

static int fmt_strnlen(const char* s, int precision) {
    int len = 0;
    if (!s) s = "(null)";
    while (s[len] && (precision < 0 || len < precision)) {
        len++;
    }
    return len;
}

static void append_str_width(char** out, size_t* left, const char* s,
                             int width, int left_adjust, int precision,
                             size_t* count) {
    int len;
    if (!s) s = "(null)";
    len = fmt_strnlen(s, precision);
    if (!left_adjust && width > len) {
        append_repeat(out, left, ' ', width - len, count);
    }
    for (int i = 0; i < len; i++) {
        append_char(out, left, s[i], count);
    }
    if (left_adjust && width > len) {
        append_repeat(out, left, ' ', width - len, count);
    }
}

static void append_uint(char** out, size_t* left, unsigned long value, unsigned base,
                        int uppercase, size_t* count) {
    char tmp[32];
    unsigned int i = 0;
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    if (value == 0) {
        append_char(out, left, '0', count);
        return;
    }
    while (value > 0 && i < sizeof(tmp)) {
        tmp[i++] = digits[value % base];
        value /= base;
    }
    while (i > 0) {
        append_char(out, left, tmp[--i], count);
    }
}

static unsigned int uint_to_reversed(char* tmp,
                                     unsigned int tmp_size,
                                     unsigned long value,
                                     unsigned base,
                                     int uppercase) {
    unsigned int i = 0;
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";

    if (value == 0) {
        if (tmp_size) tmp[i++] = '0';
        return i;
    }
    while (value > 0 && i < tmp_size) {
        tmp[i++] = digits[value % base];
        value /= base;
    }
    return i;
}

static void append_uint_format(char** out,
                               size_t* left,
                               unsigned long value,
                               unsigned base,
                               int uppercase,
                               int width,
                               int left_adjust,
                               int zero_pad,
                               int precision,
                               size_t* count) {
    char tmp[32];
    unsigned int digits = uint_to_reversed(tmp, sizeof(tmp), value, base, uppercase);
    int digit_count = (int)digits;
    int zero_count = 0;
    int total;
    char pad = (zero_pad && !left_adjust && precision < 0) ? '0' : ' ';

    if (precision == 0 && value == 0) {
        digit_count = 0;
    }
    if (precision > digit_count) {
        zero_count = precision - digit_count;
    }
    total = digit_count + zero_count;

    if (!left_adjust && width > total) {
        append_repeat(out, left, pad, width - total, count);
    }
    append_repeat(out, left, '0', zero_count, count);
    while (digit_count > 0) {
        append_char(out, left, tmp[--digit_count], count);
    }
    if (left_adjust && width > total) {
        append_repeat(out, left, ' ', width - total, count);
    }
}

static void append_uint64_hex_parts(char** out, size_t* left,
                                    unsigned long hi, unsigned long lo,
                                    int uppercase, size_t* count) {
    char tmp[16];
    unsigned int i = 0;
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";

    if (hi == 0u && lo == 0u) {
        append_char(out, left, '0', count);
        return;
    }

    while (hi != 0u || lo != 0u) {
        unsigned int nibble = (unsigned int)(lo & 0xFu);
        tmp[i++] = digits[nibble];
        lo = (lo >> 4) | (hi << 28);
        hi >>= 4;
    }

    while (i > 0u) {
        append_char(out, left, tmp[--i], count);
    }
}

static void append_uint64_oct_parts(char** out, size_t* left,
                                    unsigned long hi, unsigned long lo,
                                    size_t* count) {
    char tmp[24];
    unsigned int i = 0;

    if (hi == 0u && lo == 0u) {
        append_char(out, left, '0', count);
        return;
    }

    while (hi != 0u || lo != 0u) {
        tmp[i++] = (char)('0' + (lo & 7u));
        lo = (lo >> 3) | (hi << 29);
        hi >>= 3;
    }

    while (i > 0u) {
        append_char(out, left, tmp[--i], count);
    }
}

static void append_uint64_dec_parts(char** out, size_t* left,
                                    unsigned long hi, unsigned long lo,
                                    size_t* count) {
    char tmp[32];
    unsigned int i = 0;

    if (hi == 0u && lo == 0u) {
        append_char(out, left, '0', count);
        return;
    }

    while (hi != 0u || lo != 0u) {
        unsigned long q_hi = 0u;
        unsigned long q_lo = 0u;
        unsigned long rem = 0u;

        for (int bit = 63; bit >= 0; bit--) {
            unsigned long bitval;
            unsigned long q_bit;

            if (bit >= 32) {
                bitval = (hi >> (bit - 32)) & 1u;
            } else {
                bitval = (lo >> bit) & 1u;
            }

            rem = (rem << 1) | bitval;
            if (rem >= 10u) {
                rem -= 10u;
                q_bit = 1u;
            } else {
                q_bit = 0u;
            }

            q_hi = (q_hi << 1) | (q_lo >> 31);
            q_lo = (q_lo << 1) | q_bit;
        }

        tmp[i++] = (char)('0' + rem);
        hi = q_hi;
        lo = q_lo;
    }

    while (i > 0u) {
        append_char(out, left, tmp[--i], count);
    }
}

static void append_int(char** out, size_t* left, long value, size_t* count) {
    if (value < 0) {
        append_char(out, left, '-', count);
        append_uint(out, left, (unsigned long)(-value), 10, 0, count);
    } else {
        append_uint(out, left, (unsigned long)value, 10, 0, count);
    }
}

static void append_int_format(char** out,
                              size_t* left,
                              long value,
                              int width,
                              int left_adjust,
                              int zero_pad,
                              int precision,
                              int force_sign,
                              int space_sign,
                              size_t* count) {
    char tmp[32];
    unsigned long mag;
    unsigned int digits;
    int digit_count;
    int zero_count = 0;
    int sign_count = 0;
    int total;
    char sign = '\0';

    if (value < 0) {
        sign = '-';
        mag = (unsigned long)(-value);
    } else {
        mag = (unsigned long)value;
        if (force_sign) {
            sign = '+';
        } else if (space_sign) {
            sign = ' ';
        }
    }

    digits = uint_to_reversed(tmp, sizeof(tmp), mag, 10u, 0);
    digit_count = (int)digits;
    if (precision == 0 && mag == 0) {
        digit_count = 0;
    }
    if (precision > digit_count) {
        zero_count = precision - digit_count;
    }
    if (sign) sign_count = 1;
    total = sign_count + zero_count + digit_count;

    if (!left_adjust && width > total && !(zero_pad && precision < 0)) {
        append_repeat(out, left, ' ', width - total, count);
    }
    if (sign) {
        append_char(out, left, sign, count);
    }
    if (!left_adjust && width > total && zero_pad && precision < 0) {
        append_repeat(out, left, '0', width - total, count);
    }
    append_repeat(out, left, '0', zero_count, count);
    while (digit_count > 0) {
        append_char(out, left, tmp[--digit_count], count);
    }
    if (left_adjust && width > total) {
        append_repeat(out, left, ' ', width - total, count);
    }
}

static void append_int64(char** out, size_t* left, long long value, size_t* count) {
    union {
        unsigned long long full;
        struct {
            unsigned long lo;
            unsigned long hi;
        } parts;
    } u;

    u.full = (unsigned long long)value;
    if (value < 0) {
        unsigned long carry = (u.parts.lo == 0u) ? 1u : 0u;
        u.parts.lo = ~u.parts.lo + 1u;
        u.parts.hi = ~u.parts.hi + carry;
        append_char(out, left, '-', count);
    }
    append_uint64_dec_parts(out, left, u.parts.hi, u.parts.lo, count);
}

static void append_uint64_dec(char** out, size_t* left, unsigned long long value,
                              size_t* count) {
    union {
        unsigned long long full;
        struct {
            unsigned long lo;
            unsigned long hi;
        } parts;
    } u;

    u.full = value;
    append_uint64_dec_parts(out, left, u.parts.hi, u.parts.lo, count);
}

static void append_int_width(char** out, size_t* left, int value, int min_width,
                             size_t* count) {
    char tmp[16];
    int i = 0;
    unsigned int v = value < 0 ? (unsigned int)-value : (unsigned int)value;

    do {
        tmp[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && i < (int)sizeof(tmp));
    if (value < 0) {
        tmp[i++] = '-';
    }
    while (i < min_width && i < (int)sizeof(tmp)) {
        tmp[i++] = '0';
    }
    while (i > 0) {
        append_char(out, left, tmp[--i], count);
    }
}

static int parse_decimal_field(const char** fmt, va_list* ap, int* present) {
    int value = 0;

    *present = 0;
    if (**fmt == '*') {
        (*fmt)++;
        *present = 1;
        return va_arg(*ap, int);
    }
    while (**fmt >= '0' && **fmt <= '9') {
        *present = 1;
        value = value * 10 + (*((*fmt)++) - '0');
    }
    return value;
}

static double pow10_int(int exp) {
    double value = 1.0;

    while (exp > 0) {
        value *= 10.0;
        exp--;
    }
    while (exp < 0) {
        value /= 10.0;
        exp++;
    }
    return value;
}

static int double_is_nan(double value) {
    return value != value;
}

static int double_is_inf(double value) {
    return value != 0.0 && value == value / 2.0;
}

static int decimal_exponent(double value) {
    int exp = 0;

    if (value == 0.0) {
        return 0;
    }
    while (value >= 10.0) {
        value /= 10.0;
        exp++;
    }
    while (value < 1.0) {
        value *= 10.0;
        exp--;
    }
    return exp;
}

static void append_double_fixed_abs(char** out, size_t* left, double value,
                                    int frac_digits, int trim,
                                    size_t* count) {
    char frac[32];
    int frac_count = frac_digits;
    double rounding;
    unsigned long long whole;
    double part;

    if (frac_digits < 0) frac_digits = 6;
    if (frac_digits > (int)sizeof(frac)) frac_digits = (int)sizeof(frac);

    rounding = 0.5 * pow10_int(-frac_digits);
    value += rounding;
    whole = (unsigned long long)value;
    part = value - (double)whole;

    append_uint64_dec(out, left, whole, count);

    for (int i = 0; i < frac_digits; i++) {
        int digit;
        part *= 10.0;
        digit = (int)part;
        if (digit < 0) digit = 0;
        if (digit > 9) digit = 9;
        frac[i] = (char)('0' + digit);
        part -= digit;
    }

    if (trim) {
        while (frac_count > 0 && frac[frac_count - 1] == '0') {
            frac_count--;
        }
    }
    if (frac_count > 0) {
        append_char(out, left, '.', count);
        for (int i = 0; i < frac_count; i++) {
            append_char(out, left, frac[i], count);
        }
    }
}

static void append_double_scientific_abs(char** out, size_t* left, double value,
                                         int precision, int uppercase, int trim,
                                         size_t* count) {
    int exp;
    double scaled;

    if (precision < 0) precision = 6;
    if (precision > 30) precision = 30;
    if (value == 0.0) {
        exp = 0;
        scaled = 0.0;
    } else {
        exp = decimal_exponent(value);
        scaled = value / pow10_int(exp);
        if (scaled >= 10.0) {
            scaled /= 10.0;
            exp++;
        }
    }

    append_double_fixed_abs(out, left, scaled, precision, trim, count);
    append_char(out, left, uppercase ? 'E' : 'e', count);
    append_char(out, left, exp < 0 ? '-' : '+', count);
    if (exp < 0) exp = -exp;
    append_int_width(out, left, exp, 2, count);
}

static void append_double(char** out, size_t* left, double value, char conv,
                          int precision, size_t* count) {
    int uppercase = (conv >= 'A' && conv <= 'Z');
    double mag = value;

    if (double_is_nan(value)) {
        append_str(out, left, uppercase ? "NAN" : "nan", count);
        return;
    }
    if (double_is_inf(value)) {
        if (value < 0.0) append_char(out, left, '-', count);
        append_str(out, left, uppercase ? "INF" : "inf", count);
        return;
    }
    if (value < 0.0) {
        append_char(out, left, '-', count);
        mag = -value;
    }

    switch (conv) {
        case 'e':
        case 'E':
            append_double_scientific_abs(out, left, mag,
                                         precision < 0 ? 6 : precision,
                                         uppercase, 0, count);
            break;
        case 'g':
        case 'G': {
            int sig = precision < 0 ? 6 : precision;
            int exp;
            if (sig == 0) sig = 1;
            exp = decimal_exponent(mag);
            if (exp < -4 || exp >= sig) {
                append_double_scientific_abs(out, left, mag, sig - 1,
                                             uppercase, 1, count);
            } else {
                append_double_fixed_abs(out, left, mag, sig - (exp + 1), 1, count);
            }
            break;
        }
        case 'a':
        case 'A':
            append_str(out, left, uppercase ? "0X" : "0x", count);
            append_double_scientific_abs(out, left, mag,
                                         precision < 0 ? 6 : precision,
                                         uppercase, 0, count);
            break;
        case 'f':
        case 'F':
        default:
            append_double_fixed_abs(out, left, mag,
                                    precision < 0 ? 6 : precision,
                                    0, count);
            break;
    }
}

static int format_into(char* str, size_t size, const char* fmt, va_list ap) {
    char* out = str;
    size_t left = size;
    size_t count = 0;
    if (left > 0) *out = '\0';
    while (*fmt) {
        if (*fmt != '%') {
            append_char(&out, &left, *fmt++, &count);
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            append_char(&out, &left, '%', &count);
            fmt++;
            continue;
        }
        int left_adjust = 0;
        int zero_pad = 0;
        int force_sign = 0;
        int space_sign = 0;
        while (*fmt == '-' || *fmt == '+' || *fmt == ' ' || *fmt == '#'
            || *fmt == '0' || *fmt == '\'') {
            if (*fmt == '-') left_adjust = 1;
            if (*fmt == '0') zero_pad = 1;
            if (*fmt == '+') force_sign = 1;
            if (*fmt == ' ') space_sign = 1;
            fmt++;
        }
        int width_present = 0;
        int width = parse_decimal_field(&fmt, &ap, &width_present);
        if (width_present && width < 0) {
            left_adjust = 1;
            width = -width;
        }
        int field_present = 0;
        int precision = -1;
        if (*fmt == '.') {
            fmt++;
            precision = parse_decimal_field(&fmt, &ap, &field_present);
            if (precision < 0) precision = -1;
        }
        int long_long = 0;
        int long_count = 0;
        int short_count = 0;
        int size_t_mod = 0;
        int ptrdiff_mod = 0;
        int intmax_mod = 0;
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h' || *fmt == 't'
            || *fmt == 'j' || *fmt == 'L') {
            if (*fmt == 'l') {
                if (fmt[1] == 'l') {
                    long_long = 1;
                    fmt += 2;
                } else {
                    long_count = 1;
                    fmt++;
                }
            } else if (*fmt == 'h') {
                if (fmt[1] == 'h') {
                    short_count = 2;
                    fmt += 2;
                } else {
                    short_count = 1;
                    fmt++;
                }
            } else if (*fmt == 'z') {
                size_t_mod = 1;
                fmt++;
            } else if (*fmt == 't') {
                ptrdiff_mod = 1;
                fmt++;
            } else if (*fmt == 'j') {
                intmax_mod = 1;
                fmt++;
            } else {
                fmt++;
            }
        }
        switch (*fmt++) {
            case 's':
                append_str_width(&out, &left, va_arg(ap, const char*),
                                 width_present ? width : 0,
                                 left_adjust, precision, &count);
                break;
            case 'c':
            {
                char ch = (char)va_arg(ap, int);
                if (!left_adjust && width_present && width > 1) {
                    append_repeat(&out, &left, ' ', width - 1, &count);
                }
                append_char(&out, &left, ch, &count);
                if (left_adjust && width_present && width > 1) {
                    append_repeat(&out, &left, ' ', width - 1, &count);
                }
                break;
            }
            case 'd':
            case 'i':
                if (long_long || intmax_mod) {
                    append_int64(&out, &left, va_arg(ap, long long), &count);
                } else if (long_count || ptrdiff_mod) {
                    append_int_format(&out, &left, va_arg(ap, long),
                                      width_present ? width : 0,
                                      left_adjust, zero_pad, precision,
                                      force_sign, space_sign, &count);
                } else if (short_count) {
                    append_int_format(&out, &left, (long)(short)va_arg(ap, int),
                                      width_present ? width : 0,
                                      left_adjust, zero_pad, precision,
                                      force_sign, space_sign, &count);
                } else {
                    append_int_format(&out, &left, (long)va_arg(ap, int),
                                      width_present ? width : 0,
                                      left_adjust, zero_pad, precision,
                                      force_sign, space_sign, &count);
                }
                break;
            case 'u':
                if (long_long || intmax_mod) {
                    union {
                        unsigned long long full;
                        struct {
                            unsigned long lo;
                            unsigned long hi;
                        } parts;
                    } u;
                    u.full = va_arg(ap, unsigned long long);
                    append_uint64_dec_parts(&out, &left, u.parts.hi, u.parts.lo, &count);
                } else if (long_count || size_t_mod || ptrdiff_mod) {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned long),
                                       10u, 0, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else if (short_count) {
                    append_uint_format(&out, &left, (unsigned long)(unsigned short)va_arg(ap, unsigned int),
                                       10u, 0, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned int),
                                       10u, 0, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                }
                break;
            case 'x':
            case 'o':
                if (long_long || intmax_mod) {
                    union {
                        unsigned long long full;
                        struct {
                            unsigned long lo;
                            unsigned long hi;
                        } parts;
                    } u;
                    u.full = va_arg(ap, unsigned long long);
                    if (fmt[-1] == 'o') {
                        append_uint64_oct_parts(&out, &left, u.parts.hi, u.parts.lo, &count);
                    } else {
                        append_uint64_hex_parts(&out, &left, u.parts.hi, u.parts.lo, 0, &count);
                    }
                } else if (long_count || size_t_mod || ptrdiff_mod) {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned long),
                                       fmt[-1] == 'o' ? 8u : 16u, 0,
                                       width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else if (short_count) {
                    append_uint_format(&out, &left, (unsigned long)(unsigned short)va_arg(ap, unsigned int),
                                       fmt[-1] == 'o' ? 8u : 16u, 0,
                                       width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned int),
                                       fmt[-1] == 'o' ? 8u : 16u, 0,
                                       width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                }
                break;
            case 'X':
                if (long_long || intmax_mod) {
                    union {
                        unsigned long long full;
                        struct {
                            unsigned long lo;
                            unsigned long hi;
                        } parts;
                    } u;
                    u.full = va_arg(ap, unsigned long long);
                    append_uint64_hex_parts(&out, &left, u.parts.hi, u.parts.lo, 1, &count);
                } else if (long_count || size_t_mod || ptrdiff_mod) {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned long),
                                       16u, 1, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else if (short_count) {
                    append_uint_format(&out, &left, (unsigned long)(unsigned short)va_arg(ap, unsigned int),
                                       16u, 1, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                } else {
                    append_uint_format(&out, &left, (unsigned long)va_arg(ap, unsigned int),
                                       16u, 1, width_present ? width : 0,
                                       left_adjust, zero_pad, precision, &count);
                }
                break;
            case 'p':
                append_str(&out, &left, "0x", &count);
                append_uint(&out, &left, (unsigned long)(unsigned int)va_arg(ap, void*), 16, 0, &count);
                break;
            case 'm':
                append_str_width(&out, &left, strerror(errno),
                                 width_present ? width : 0,
                                 left_adjust, precision, &count);
                break;
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A':
                append_double(&out, &left, va_arg(ap, double), fmt[-1],
                              precision, &count);
                break;
            default:
                append_char(&out, &left, '%', &count);
                append_char(&out, &left, fmt[-1], &count);
                break;
        }
    }
    if (size > 0) {
        if (left > 0) {
            *out = '\0';
        } else {
            str[size - 1] = '\0';
        }
    }
    return (int)count;
}

int vsnprintf(char* str, size_t size, const char* format, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int n = format_into(str, size, format, copy);
    va_end(copy);
    return n;
}

int snprintf(char* str, size_t size, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(str, size, format, ap);
    va_end(ap);
    return n;
}

int vsprintf(char* str, const char* format, va_list ap) {
    return vsnprintf(str, (size_t)-1, format, ap);
}

int sprintf(char* str, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsprintf(str, format, ap);
    va_end(ap);
    return n;
}

static int vprint_to_fd(int fd, const char* format, va_list ap) {
    char buf[1024];
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int n = vsnprintf(buf, sizeof(buf), format, ap_copy);
    va_end(ap_copy);
    if (n < 0) return n;
    if (n > (int)sizeof(buf) - 1) {
        char* dyn = (char*)malloc((size_t)n + 1u);
        if (!dyn) return -1;
        va_list ap2;
        va_copy(ap2, ap);
        vsnprintf(dyn, (size_t)n + 1u, format, ap2);
        va_end(ap2);
        if (fd == 1 || fd == 2) {
            sys_write(dyn, (uint32_t)n);
        } else {
            sys_writefd(fd, dyn, (uint32_t)n);
        }
        free(dyn);
        return n;
    }
    if (fd == 1 || fd == 2) {
        sys_write(buf, (uint32_t)n);
    } else {
        sys_writefd(fd, buf, (uint32_t)n);
    }
    return n;
}

int vprintf(const char* format, va_list ap) {
    return vprint_to_fd(1, format, ap);
}

int printf(const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vprintf(format, ap);
    va_end(ap);
    return n;
}

int vfprintf(FILE* stream, const char* format, va_list ap) {
    if (!stream) return -1;
    char buf[1024];
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int n = vsnprintf(buf, sizeof(buf), format, ap_copy);
    va_end(ap_copy);
    if (n < 0) return n;
    if (n > (int)sizeof(buf) - 1) {
        char* dyn = (char*)malloc((size_t)n + 1u);
        if (!dyn) return -1;
        va_list ap2;
        va_copy(ap2, ap);
        vsnprintf(dyn, (size_t)n + 1u, format, ap2);
        va_end(ap2);
        stream_write_raw(stream, dyn, (size_t)n);
        free(dyn);
        return n;
    }
    stream_write_raw(stream, buf, (size_t)n);
    return n;
}

int fprintf(FILE* stream, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vfprintf(stream, format, ap);
    va_end(ap);
    return n;
}

int vdprintf(int fd, const char* format, va_list ap) {
    return vprint_to_fd(fd, format, ap);
}

int dprintf(int fd, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vdprintf(fd, format, ap);
    va_end(ap);
    return n;
}

int vasprintf(char** strp, const char* format, va_list ap) {
    if (!strp) return -1;
    char tmp[1];
    va_list ap1;
    va_copy(ap1, ap);
    int n = vsnprintf(tmp, 0, format, ap1);
    va_end(ap1);
    if (n < 0) return n;
    char* out = (char*)malloc((size_t)n + 1u);
    if (!out) return -1;
    va_list ap2;
    va_copy(ap2, ap);
    vsnprintf(out, (size_t)n + 1u, format, ap2);
    va_end(ap2);
    *strp = out;
    return n;
}

int asprintf(char** strp, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vasprintf(strp, format, ap);
    va_end(ap);
    return n;
}

void perror(const char* s) {
    if (s && *s) {
        fputs(s, stderr);
        fputs(": ", stderr);
    }
    fputs(strerror(errno), stderr);
    fputc('\n', stderr);
}

char* strcat(char* dest, const char* src) {
    char* d = dest + strlen(dest);
    while ((*d++ = *src++)) {
    }
    return dest;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strcoll(const char* a, const char* b) {
    return strcmp(a, b);
}

int strncmp(const char* a, const char* b, size_t n) {
    while (n > 0 && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (n == 0) return 0;
    return (unsigned char)*a - (unsigned char)*b;
}

char* strchr(const char* s, int c) {
    char ch = (char)c;
    while (*s) {
        if (*s == ch) return (char*)s;
        s++;
    }
    return ch == '\0' ? (char*)s : 0;
}

char* strrchr(const char* s, int c) {
    const char* last = 0;
    char ch = (char)c;
    while (*s) {
        if (*s == ch) last = s;
        s++;
    }
    if (ch == '\0') return (char*)s;
    return (char*)last;
}

char* strcpy(char* dest, const char* src) {
    char* d = dest;
    while ((*d++ = *src++)) {
    }
    return dest;
}

char* stpcpy(char* dest, const char* src) {
    while ((*dest = *src) != '\0') {
        dest++;
        src++;
    }
    return dest;
}

char* strncpy(char* dest, const char* src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) {
        dest[i] = src[i];
    }
    for (; i < n; i++) {
        dest[i] = '\0';
    }
    return dest;
}

char* stpncpy(char* dest, const char* src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) {
        dest[i] = src[i];
    }
    if (i < n) {
        char* end = dest + i;
        for (; i < n; i++) {
            dest[i] = '\0';
        }
        return end;
    }
    return dest + n;
}

void* memcpy(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dest;
}

void* mempcpy(void* dest, const void* src, size_t n) {
    return (unsigned char*)memcpy(dest, src, n) + n;
}

void* memmove(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dest;
}

void* memset(void* s, int c, size_t n) {
    unsigned char* p = (unsigned char*)s;
    for (size_t i = 0; i < n; i++) p[i] = (unsigned char)c;
    return s;
}

int memcmp(const void* a, const void* b, size_t n) {
    const unsigned char* pa = (const unsigned char*)a;
    const unsigned char* pb = (const unsigned char*)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) {
            return (int)pa[i] - (int)pb[i];
        }
    }
    return 0;
}

void* memchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char ch = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == ch) {
            return (void*)(p + i);
        }
    }
    return 0;
}

void* memrchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char ch = (unsigned char)c;
    for (size_t i = n; i > 0u; i--) {
        if (p[i - 1u] == ch) return (void*)(p + i - 1u);
    }
    return 0;
}

char* strdup(const char* s) {
    size_t n = strlen(s) + 1u;
    char* out = (char*)malloc(n);
    if (!out) return 0;
    memcpy(out, s, n);
    return out;
}

char* strndup(const char* s, size_t n) {
    size_t len = 0;
    char* out;

    if (!s) return 0;
    while (len < n && s[len]) {
        len++;
    }
    out = (char*)malloc(len + 1u);
    if (!out) return 0;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

size_t strlen(const char* s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

size_t strnlen(const char* s, size_t maxlen) {
    size_t n = 0;
    while (s && n < maxlen && s[n]) n++;
    return n;
}

static int c_tolower(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
    return c;
}

int strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        int ca = c_tolower((unsigned char)*a);
        int cb = c_tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return c_tolower((unsigned char)*a) - c_tolower((unsigned char)*b);
}

int stricmp(const char* a, const char* b) {
    return strcasecmp(a, b);
}

int strnicmp(const char* a, const char* b, size_t n) {
    while (n > 0 && *a && *b) {
        int ca = c_tolower((unsigned char)*a);
        int cb = c_tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
        n--;
    }
    if (n == 0) return 0;
    return c_tolower((unsigned char)*a) - c_tolower((unsigned char)*b);
}

size_t strspn(const char* s, const char* accept) {
    size_t n = 0;
    while (*s) {
        const char* a = accept;
        int ok = 0;
        while (*a) {
            if (*s == *a++) {
                ok = 1;
                break;
            }
        }
        if (!ok) break;
        s++;
        n++;
    }
    return n;
}

size_t strcspn(const char* s, const char* reject) {
    size_t n = 0;
    while (*s) {
        const char* r = reject;
        int hit = 0;
        while (*r) {
            if (*s == *r++) {
                hit = 1;
                break;
            }
        }
        if (hit) break;
        s++;
        n++;
    }
    return n;
}

char* strpbrk(const char* s, const char* accept) {
    while (*s) {
        const char* a = accept;
        while (*a) {
            if (*s == *a++) {
                return (char*)s;
            }
        }
        s++;
    }
    return 0;
}

char* strstr(const char* haystack, const char* needle) {
    if (!*needle) return (char*)haystack;
    for (; *haystack; haystack++) {
        const char* h = haystack;
        const char* n = needle;
        while (*h && *n && *h == *n) {
            h++;
            n++;
        }
        if (!*n) return (char*)haystack;
    }
    return 0;
}

char* strcasestr(const char* haystack, const char* needle) {
    size_t needle_len;
    if (!*needle) return (char*)haystack;
    needle_len = strlen(needle);
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, needle_len) == 0) {
            return (char*)haystack;
        }
    }
    return 0;
}

char* strchrnul(const char* s, int c) {
    char ch = (char)c;
    while (*s && *s != ch) {
        s++;
    }
    return (char*)s;
}

char* strsep(char** stringp, const char* delim) {
    char* start;
    char* end;

    if (!stringp || !*stringp) return 0;
    start = *stringp;
    if (!delim || !*delim) {
        *stringp = 0;
        return start;
    }
    end = strpbrk(start, delim);
    if (!end) {
        *stringp = 0;
        return start;
    }
    *end = '\0';
    *stringp = end + 1;
    return start;
}

int strverscmp(const char* a, const char* b) {
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            const char* az = a;
            const char* bz = b;
            const char* an;
            const char* bn;
            size_t alen;
            size_t blen;

            while (*az == '0') az++;
            while (*bz == '0') bz++;
            an = az;
            bn = bz;
            while (*an >= '0' && *an <= '9') an++;
            while (*bn >= '0' && *bn <= '9') bn++;
            alen = (size_t)(an - az);
            blen = (size_t)(bn - bz);
            if (alen != blen) return alen < blen ? -1 : 1;
            for (size_t i = 0; i < alen; i++) {
                if (az[i] != bz[i]) {
                    return (unsigned char)az[i] - (unsigned char)bz[i];
                }
            }
            if ((az - a) != (bz - b)) return (az - a) < (bz - b) ? -1 : 1;
            a = an;
            b = bn;
            continue;
        }
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

char* strtok(char* s, const char* delim) {
    static char* save;
    if (!s) s = save;
    if (!s) return 0;
    s += strspn(s, delim);
    if (*s == '\0') {
        save = 0;
        return 0;
    }
    char* end = s + strcspn(s, delim);
    if (*end) {
        *end++ = '\0';
        save = end;
    } else {
        save = 0;
    }
    return s;
}

char* strtok_r(char* s, const char* delim, char** saveptr) {
    char* cur;
    char* end;

    if (s) {
        cur = s;
    } else if (saveptr && *saveptr) {
        cur = *saveptr;
    } else {
        return 0;
    }

    cur += strspn(cur, delim);
    if (*cur == '\0') {
        if (saveptr) *saveptr = 0;
        return 0;
    }

    end = cur + strcspn(cur, delim);
    if (*end != '\0') {
        *end = '\0';
        if (saveptr) *saveptr = end + 1;
    } else if (saveptr) {
        *saveptr = 0;
    }
    return cur;
}

void qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
    unsigned char* a = (unsigned char*)base;
    unsigned char* tmp = (unsigned char*)malloc(size);
    if (!tmp) {
        return;
    }
    for (size_t i = 0; i < nmemb; i++) {
        for (size_t j = i + 1; j < nmemb; j++) {
            unsigned char* pi = a + i * size;
            unsigned char* pj = a + j * size;
            if (compar(pi, pj) > 0) {
                memcpy(tmp, pi, size);
                memcpy(pi, pj, size);
                memcpy(pj, tmp, size);
            }
        }
    }
    free(tmp);
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
    const unsigned char* a = (const unsigned char*)base;
    size_t lo = 0;
    size_t hi = nmemb;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const void* p = a + mid * size;
        int cmp = compar(key, p);
        if (cmp < 0) {
            hi = mid;
        } else if (cmp > 0) {
            lo = mid + 1;
        } else {
            return (void*)p;
        }
    }
    return 0;
}

int atoi(const char* nptr) {
    return (int)strtol(nptr, 0, 10);
}

long long atoll(const char* nptr) {
    return strtoll(nptr, 0, 10);
}

static int digit_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

long int strtol(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    long sign = 1;
    long value = 0;
    int d;

    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    if (*s == '+') s++;
    else if (*s == '-') { sign = -1; s++; }

    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        } else if (s[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    }

    while ((d = digit_value(*s)) >= 0 && d < base) {
        value = value * base + d;
        s++;
    }

    if (endptr) *endptr = (char*)s;
    return value * sign;
}

unsigned long int strtoul(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    unsigned long value = 0;
    int d;

    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        } else if (s[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    }

    while ((d = digit_value(*s)) >= 0 && d < base) {
        value = value * base + (unsigned long)d;
        s++;
    }

    if (endptr) *endptr = (char*)s;
    return value;
}

long long int strtoll(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    long long sign = 1;
    unsigned long long value = 0;
    int d;

    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    if (*s == '+') s++;
    else if (*s == '-') { sign = -1; s++; }

    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        } else if (s[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    }

    while ((d = digit_value(*s)) >= 0 && d < base) {
        value = value * (unsigned long long)base + (unsigned long long)d;
        s++;
    }

    if (endptr) *endptr = (char*)s;
    return (long long)(value * (unsigned long long)sign);
}

unsigned long long int strtoull(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    unsigned long long value = 0;
    int d;

    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        } else if (s[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    }

    while ((d = digit_value(*s)) >= 0 && d < base) {
        value = value * (unsigned long long)base + (unsigned long long)d;
        s++;
    }

    if (endptr) *endptr = (char*)s;
    return value;
}

float strtof(const char* nptr, char** endptr) {
    return (float)strtold(nptr, endptr);
}

long double strtold(const char* nptr, char** endptr) {
    const char* s = nptr;
    int sign = 1;
    long double value = 0.0;
    int d;

    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') s++;
    if (*s == '+') s++;
    else if (*s == '-') { sign = -1; s++; }

    while ((d = digit_value(*s)) >= 0 && d < 10) {
        value = value * 10.0 + (long double)d;
        s++;
    }

    if (*s == '.') {
        long double place = 0.1;
        s++;
        while ((d = digit_value(*s)) >= 0 && d < 10) {
            value += (long double)d * place;
            place *= 0.1;
            s++;
        }
    }

    if (endptr) *endptr = (char*)s;
    return value * sign;
}

double strtod(const char* nptr, char** endptr) {
    return (double)strtold(nptr, endptr);
}

long double ldexpl(long double x, int exp) {
    if (exp > 0) {
        while (exp--) x *= 2.0L;
    } else {
        while (exp++) x *= 0.5L;
    }
    return x;
}

double ldexp(double x, int exp) {
    return (double)ldexpl((long double)x, exp);
}

void (*__smallos_fini_hook)(void);
static void (*__smallos_atexit_handlers[16])(void);
static int __smallos_atexit_count;

typedef struct smallos_dlfcn_services {
    void* (*dlopen)(const char* filename, int flag);
    void* (*dlsym)(void* handle, const char* symbol);
    int (*dlclose)(void* handle);
    const char* (*dlerror)(void);
} smallos_dlfcn_services_t;

smallos_dlfcn_services_t* __smallos_dlfcn_services;
static const char* __smallos_static_dlerror;

static void __smallos_set_static_dlerror(const char* msg) {
    __smallos_static_dlerror = msg;
}

__attribute__((weak, noreturn)) void exit(int code) {
    while (__smallos_atexit_count > 0) {
        void (*fn)(void) = __smallos_atexit_handlers[--__smallos_atexit_count];
        if (fn) {
            fn();
        }
    }
    if (__smallos_fini_hook) {
        __smallos_fini_hook();
    }
    sys_exit(code);
    for (;;) {}
}

__attribute__((noreturn)) void _exit(int status) {
    sys_exit(status);
    for (;;) {}
}

__attribute__((noreturn)) void abort(void) {
    raise(SIGABRT);
    sys_exit(128 + SIGABRT);
    for (;;) {}
}

__attribute__((weak)) int atexit(void (*function)(void)) {
    if (!function) {
        errno = EINVAL;
        return -1;
    }
    if (__smallos_atexit_count >= (int)(sizeof(__smallos_atexit_handlers) /
                                        sizeof(__smallos_atexit_handlers[0]))) {
        errno = ENOMEM;
        return -1;
    }
    __smallos_atexit_handlers[__smallos_atexit_count++] = function;
    return 0;
}

char* getenv(const char* name) {
    extern char** environ;
    size_t name_len;

    if (!name || !name[0] || !environ) {
        return 0;
    }

    name_len = strlen(name);
    for (unsigned int i = 0; environ[i]; i++) {
        if (strncmp(environ[i], name, name_len) == 0 && environ[i][name_len] == '=') {
            return environ[i] + name_len + 1;
        }
    }
    return 0;
}

void* dlopen(const char* filename, int flag) {
    if (__smallos_dlfcn_services && __smallos_dlfcn_services->dlopen) {
        return __smallos_dlfcn_services->dlopen(filename, flag);
    }
    __smallos_set_static_dlerror("dynamic loader unavailable");
    errno = ENOSYS;
    return 0;
}

const char* dlerror(void) {
    const char* msg;
    if (__smallos_dlfcn_services && __smallos_dlfcn_services->dlerror) {
        return __smallos_dlfcn_services->dlerror();
    }
    msg = __smallos_static_dlerror;
    __smallos_static_dlerror = 0;
    return msg;
}

void* dlsym(void* handle, const char* symbol) {
    if (__smallos_dlfcn_services && __smallos_dlfcn_services->dlsym) {
        return __smallos_dlfcn_services->dlsym(handle, symbol);
    }
    __smallos_set_static_dlerror("dynamic loader unavailable");
    return 0;
}

int dlclose(void* handle) {
    if (__smallos_dlfcn_services && __smallos_dlfcn_services->dlclose) {
        return __smallos_dlfcn_services->dlclose(handle);
    }
    __smallos_set_static_dlerror("dynamic loader unavailable");
    errno = ENOSYS;
    return -1;
}
