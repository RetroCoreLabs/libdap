/*
 * dap_address.c - the one reader of numbers and addresses that a client sends as text.
 *
 * The Debug Adapter Protocol has one rule for an address typed by a user (the asAddress field of
 * dataBreakpointInfo): "a decimal value, or hex value if it is prefixed with 0x". A number with no
 * mark is therefore decimal. The other marks are additions for machines with octal manuals.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dap_server.h"

/* The digits of text[0..length) in the base; -1 for any other character or more than 32 bits. */
static int read_digits(const char *text, size_t length, unsigned base, uint32_t *out)
{
    uint32_t value = 0;
    if (length == 0)
    {
        return -1;
    }
    for (size_t i = 0; i < length; i++)
    {
        const char c = text[i];
        unsigned digit;
        if (c >= '0' && c <= '9')
        {
            digit = (unsigned)(c - '0');
        }
        else if (c >= 'a' && c <= 'f')
        {
            digit = (unsigned)(c - 'a') + 10u;
        }
        else if (c >= 'A' && c <= 'F')
        {
            digit = (unsigned)(c - 'A') + 10u;
        }
        else
        {
            return -1;
        }
        if (digit >= base || value > (UINT32_MAX - digit) / base)
        {
            return -1;
        }
        value = value * base + digit;
    }
    *out = value;
    return 0;
}

int dap_parse_number(const char *text, size_t length, unsigned bare_base, uint32_t *out)
{
    if (!text || !out)
    {
        return -1;
    }
    while (length > 0 && (text[0] == ' ' || text[0] == '\t'))
    {
        text++;
        length--;
    }
    while (length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\t'))
    {
        length--;
    }
    if (length == 0)
    {
        return -1;
    }
    /* 0x first: in 0x1B and 0x1D the last character is a digit, not a mark */
    if (length > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        return read_digits(text + 2, length - 2, 16, out);
    }
    switch (text[length - 1])
    {
    case 'B':
    case 'b':
        return read_digits(text, length - 1, 8, out);
    case 'D':
    case 'd':
        return read_digits(text, length - 1, 10, out);
    case 'H':
    case 'h':
        return read_digits(text, length - 1, 16, out);
    default:
        break;
    }
    if (text[0] == 'D' || text[0] == 'd')
    {
        return read_digits(text + 1, length - 1, 10, out);
    }
    if (length > 1 && text[0] == '0')
    {
        return read_digits(text, length, 8, out);
    }
    return read_digits(text, length, bare_base, out);
}

const char *dap_take_address_space(const char *text, DAPDataBreakpointAddressSpace *space)
{
    static const struct
    {
        const char *name;
        DAPDataBreakpointAddressSpace space;
    } names[] = {
        {"phys:", DAP_DATA_BP_ADDR_PHYSICAL}, {"P:", DAP_DATA_BP_ADDR_PHYSICAL},
        {"ispace:", DAP_DATA_BP_ADDR_ISPACE}, {"I:", DAP_DATA_BP_ADDR_ISPACE},
        {"dspace:", DAP_DATA_BP_ADDR_DSPACE}, {"D:", DAP_DATA_BP_ADDR_DSPACE},
        {"virt:", DAP_DATA_BP_ADDR_VIRTUAL},  {"V:", DAP_DATA_BP_ADDR_VIRTUAL},
    };
    *space = DAP_DATA_BP_ADDR_VIRTUAL;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    {
        const size_t n = strlen(names[i].name);
        if (strncmp(text, names[i].name, n) == 0)
        {
            *space = names[i].space;
            return text + n;
        }
    }
    return text;
}

int dap_parse_memory_reference(const char *text, DAPDataBreakpointAddressSpace *space, int8_t *pil,
                               uint32_t *address)
{
    *pil = -1;
    const char *const number = dap_take_address_space(text, space);
    const char *const at = strchr(number, '@');
    if (dap_parse_number(number, at ? (size_t)(at - number) : strlen(number), 10, address) != 0)
    {
        return -1;
    }
    if (at)
    {
        /* as before: a level that is not 0 to 15 means the current one */
        const int level = atoi(at + 1);
        if (level >= 0 && level <= 15)
        {
            *pil = (int8_t)level;
        }
    }
    return 0;
}
