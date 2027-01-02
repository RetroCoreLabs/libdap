/*
 * test_address_text.c - numbers and addresses that a client sends as text (dap_address.c).
 *
 * The C# server of RetroCore (NumberText) reads the same forms, but for the H at the end; one client
 * talks to both.
 */

#include <stdio.h>
#include <string.h>

#include "dap_server.h"

static int s_failed = 0;
static int s_checks = 0;

static void check(int ok, const char *text)
{
    s_checks++;
    if (!ok)
    {
        printf("  FAIL: %s\n", text);
        s_failed++;
    }
}

int main(void)
{
    static const struct
    {
        const char *text;
        unsigned bare_base;
        uint32_t value;
    } good[] = {
        {"71446", 10, 71446},   {"71446B", 10, 071446}, {"71446b", 10, 071446}, {"71446D", 10, 71446},
        {"D71446", 10, 71446},  {"071446", 10, 071446}, {"0x7326", 10, 0x7326}, {"7326H", 10, 0x7326},
        {"0x71446B", 10, 0x71446B}, {"0x1D", 10, 0x1D}, {"0", 10, 0},           {" 12 ", 10, 12},
        {"71446", 8, 071446},   {"71446D", 8, 71446},   {"0x7326", 8, 0x7326},  {"0xFFFFFFFF", 10, 0xFFFFFFFFu},
    };
    static const char *const bad[] = {"", " ", "0x", "B", "D", "089", "8B", "12A", "zz", "1 2", "-1", "0x100000000"};
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++)
    {
        uint32_t v = 0;
        check(dap_parse_number(good[i].text, strlen(good[i].text), good[i].bare_base, &v) == 0 && v == good[i].value,
              good[i].text);
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
    {
        uint32_t v = 0;
        check(dap_parse_number(bad[i], strlen(bad[i]), 10, &v) != 0, bad[i]);
    }

    static const struct
    {
        const char *text;
        DAPDataBreakpointAddressSpace space;
        int pil;
        uint32_t address;
    } refs[] = {
        {"phys:71446B", DAP_DATA_BP_ADDR_PHYSICAL, -1, 071446}, {"phys:71446", DAP_DATA_BP_ADDR_PHYSICAL, -1, 71446},
        {"P:0x10000", DAP_DATA_BP_ADDR_PHYSICAL, -1, 0x10000},  {"114552B@1", DAP_DATA_BP_ADDR_VIRTUAL, 1, 0114552},
        {"D:100D@3", DAP_DATA_BP_ADDR_DSPACE, 3, 100},          {"ispace:0xBA60@0", DAP_DATA_BP_ADDR_ISPACE, 0, 0xBA60},
        {"virt:0100", DAP_DATA_BP_ADDR_VIRTUAL, -1, 0100},
    };
    for (size_t i = 0; i < sizeof refs / sizeof refs[0]; i++)
    {
        DAPDataBreakpointAddressSpace space;
        int8_t pil;
        uint32_t address = 0;
        check(dap_parse_memory_reference(refs[i].text, &space, &pil, &address) == 0 && space == refs[i].space &&
                  pil == refs[i].pil && address == refs[i].address,
              refs[i].text);
    }
    DAPDataBreakpointAddressSpace space;
    int8_t pil;
    uint32_t address;
    check(dap_parse_memory_reference("phys:", &space, &pil, &address) != 0, "phys: with no number");

    printf("address_text: %d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
