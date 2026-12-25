/*
 * SummerCart64: back to its menu without RESET, for libdragon ROMs.
 *
 * The cartridge is told to start the menu (BOOT_MODE = 0) and to put its bootloader where the ROM was
 * (BOOTLOADER_SWITCH = 1); then the boot code now at 0x10000000, the bootloader's, is run as the console's start-up
 * runs it. The RCP is quietened first: RSP halted, RDP given half a second to finish, the controller bus left idle,
 * every interrupt masked. Nothing of the program runs again.
 *
 * The bootloader's boot code is made for a CIC-6102. libdragon's own is not involved. Registers are driven by
 * hand with interrupts off: PI block transfers for the cartridge's registers, the waits time-limited.
 */
#include <libdragon.h>
#include <string.h>
#include "link.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define SP_STATUS_R    REG(0xA4040010)
#define DPC_STATUS_R   REG(0xA410000C)
#define MI_MODE_R      REG(0xA4300000)
#define MI_MASK_R      REG(0xA430000C)
#define VI_CURRENT_R   REG(0xA4400010)
#define AI_CONTROL_R   REG(0xA4500008)
#define AI_STATUS_R    REG(0xA450000C)
#define PI_DRAM_R      REG(0xA4600000)
#define PI_CART_R      REG(0xA4600004)
#define PI_RD_LEN_R    REG(0xA4600008)
#define PI_WR_LEN_R    REG(0xA460000C)
#define PI_STATUS_R    REG(0xA4600010)
#define SI_STATUS_R    REG(0xA4800018)

#define SC64_SCR    0x1FFF0000
#define SC64_DATA0  0x1FFF0004
#define SC64_DATA1  0x1FFF0008
#define SC64_KEY    0x1FFF0010
#define SC64_CMD_CONFIG_SET 'C'
#define SC64_CFG_BOOTLOADER_SWITCH 0
#define SC64_CFG_BOOT_MODE 5

#define TICKS_PER_MS (93750000 / 2 / 1000)

static uint32_t sWord[4] __attribute__((aligned(16)));
static uint32_t sBoot[1024] __attribute__((aligned(16)));

static uint32_t count(void) {
    uint32_t c;
    __asm__ volatile("mfc0 %0, $9" : "=r"(c));
    return c;
}

static int elapsed(uint32_t since, uint32_t ms) {
    return count() - since > ms * TICKS_PER_MS;
}

static void pi_idle(void) {
    uint32_t t0 = count();
    while ((PI_STATUS_R & 3) && !elapsed(t0, 100)) {}
}

static void pi_block(int to_cart, uint32_t cart, void *ram, uint32_t bytes) {
    pi_idle();
    PI_DRAM_R = (uint32_t)ram & 0x1FFFFFFF;
    PI_CART_R = cart;
    if (to_cart) {
        PI_RD_LEN_R = bytes - 1;
    } else {
        PI_WR_LEN_R = bytes - 1;
    }
    pi_idle();
    PI_STATUS_R = 2;                         /* clear the PI interrupt */
}

static uint32_t reg_read(uint32_t address) {
    pi_block(0, address, sWord, 4);
    return *(volatile uint32_t *)UncachedAddr(sWord);
}

static void reg_write(uint32_t address, uint32_t value) {
    *(volatile uint32_t *)UncachedAddr(sWord) = value;
    pi_block(1, address, sWord, 4);
}

static void sc_set(uint32_t id, uint32_t value) {
    uint32_t t0 = count();
    reg_write(SC64_DATA0, id);
    reg_write(SC64_DATA1, value);
    reg_write(SC64_SCR, SC64_CMD_CONFIG_SET);
    while ((reg_read(SC64_SCR) & 0x80000000u) && !elapsed(t0, 500)) {}
}

/*
 * Boot code run as the console's own start-up runs it: in the RSP's data memory after the 64 bytes of the ROM's header, and
 * with what the start-up says in the registers (libdragon's boot/ipl3.c reads them, boot/boot_trampoline.S has the rest).
 */
static void __attribute__((noreturn)) run_boot_code(const uint32_t *rom_start, uint32_t tv_type) {
    enum { kDmem = (int)0xA4000000, kHeader = 0x40, kSize = 0x1000, kSeed6102 = 0x3F };
    for (int at = kHeader; at < kSize; at += 4)
        REG((uint32_t)kDmem + at) = rom_start[at / 4];
    C0_WRITE_STATUS(C0_STATUS_CU0 | C0_STATUS_CU1 | C0_STATUS_FR);      /* no interrupts */
    register uint32_t rom_type __asm__("$19") = 0;          /* s3: a cartridge */
    register uint32_t tv __asm__("$20") = tv_type;          /* s4 */
    register uint32_t reset_type __asm__("$21") = 0;        /* s5: switched on, not reset */
    register uint32_t seed __asm__("$22") = kSeed6102;      /* s6 */
    register uint32_t version __asm__("$23") = 0;           /* s7 */
    register uint32_t entry __asm__("$11") = (uint32_t)kDmem + kHeader;     /* t3 */
    __asm__ volatile(
        ".set push\n .set noreorder\n"
        "li $29, 0xA4001FF0\n"
        "li $31, 0xA4001550\n"
        "jr %0\n nop\n"
        ".set pop" : : "r"(entry), "r"(rom_type), "r"(tv), "r"(reset_type), "r"(seed), "r"(version) : "memory");
    __builtin_unreachable();
}

void link_to_menu(void) {
    uint32_t tv = (uint32_t)get_tv_type();
    disable_interrupts();
    data_cache_hit_writeback_invalidate(sWord, sizeof(sWord));
    data_cache_hit_writeback_invalidate(sBoot, sizeof(sBoot));

    reg_write(SC64_KEY, 0x00000000);
    reg_write(SC64_KEY, 0x5F554E4C);
    reg_write(SC64_KEY, 0x4F434B5F);
    sc_set(SC64_CFG_BOOT_MODE, 0);
    sc_set(SC64_CFG_BOOTLOADER_SWITCH, 1);

    /* The RSP: a task under way gets half a second to end, then halt with every flag cleared (IPL3's value). */
    uint32_t t0 = count();
    while (!(SP_STATUS_R & 1) && !elapsed(t0, 500)) {}
    SP_STATUS_R = 0x00AAAAAE;
    /* The RDP: let it finish what it was handed. (A hung RDP is not reset by this, nor by RESET: power off.) */
    t0 = count();
    while ((DPC_STATUS_R & ((1 << 8) | (1 << 6) | (1 << 9) | (1 << 10))) && !elapsed(t0, 500)) {}
    /* The controller bus. */
    t0 = count();
    while ((SI_STATUS_R & 3) && !elapsed(t0, 100)) {}
    MI_MASK_R = 0x555;                       /* every interrupt source off */
    SI_STATUS_R = 0;
    AI_CONTROL_R = 0;
    AI_STATUS_R = 0;
    MI_MODE_R = 0x800;                       /* clear the DP interrupt */
    VI_CURRENT_R = 0;                        /* clear the VI interrupt */

    pi_block(0, 0x10000000, sBoot, 0x1000);
    PI_STATUS_R = 3;                         /* reset the PI, clear its interrupt */
    run_boot_code((const uint32_t *)UncachedAddr(sBoot), tv);
}
