#include "ahci.h"
#include "pci.h"
#include "../block/blockdev.h"
#include "../mm/heap.h"
#include "../lib/string.h"
#include "../lib/console.h"

namespace {

constexpr uint32_t SECTOR = 512;
constexpr uint32_t BOUNCE_SECTORS = 128;           // 64 KiB per command
constexpr uint32_t SIG_ATA = 0x00000101;
constexpr uint32_t PxCMD_ST = 1 << 0, PxCMD_FRE = 1 << 4, PxCMD_FR = 1 << 14, PxCMD_CR = 1 << 15;
constexpr uint32_t PxIS_TFES = 1u << 30;
constexpr uint8_t ATA_IDENTIFY = 0xEC, ATA_READ_DMA_EXT = 0x25, ATA_WRITE_DMA_EXT = 0x35, ATA_FLUSH_EXT = 0xEA;

struct HbaPort {
    uint32_t clb, clbu, fb, fbu, is, ie, cmd, rsv0, tfd, sig, ssts, sctl, serr, sact, ci, sntf, fbs;
    uint32_t rsv1[11], vendor[4];
};
struct HbaMem {
    uint32_t cap, ghc, is, pi, vs, ccc_ctl, ccc_pts, em_loc, em_ctl, cap2, bohc;
    uint8_t rsv[0xA0 - 0x2C], vendor[0x100 - 0xA0];
    HbaPort ports[32];
};
struct CmdHeader {
    uint16_t flags;          // CFL (bits 0-4), W (bit 6)
    uint16_t prdtl;
    uint32_t prdbc, ctba, ctbau, rsv[4];
};
struct Prd { uint32_t dba, dbau, rsv, dbc; };
static_assert(sizeof(HbaPort) == 0x80, "AHCI port registers are 0x80 bytes");
static_assert(sizeof(CmdHeader) == 32, "AHCI command header is 32 bytes");
struct CmdTable {
    uint8_t cfis[64], acmd[16], rsv[48];
    Prd prdt[1];
};

void* alloc_aligned(uint32_t size, uint32_t align) {
    auto p = reinterpret_cast<uintptr_t>(heap::alloc(size + align));
    if (!p) return nullptr;
    p = (p + align - 1) & ~static_cast<uintptr_t>(align - 1);
    memset(reinterpret_cast<void*>(p), 0, size);
    return reinterpret_cast<void*>(p);
}

class AhciDisk : public BlockDevice {
public:
    explicit AhciDisk(volatile HbaPort* port) : port_(port) {}

    bool setup() {
        stop();
        list_ = static_cast<CmdHeader*>(alloc_aligned(1024, 1024));
        fis_ = alloc_aligned(256, 256);
        table_ = static_cast<CmdTable*>(alloc_aligned(sizeof(CmdTable), 128));
        bounce_ = static_cast<uint8_t*>(alloc_aligned(BOUNCE_SECTORS * SECTOR, 16));
        if (!list_ || !fis_ || !table_ || !bounce_) return false;
        port_->clb = reinterpret_cast<uint32_t>(list_); port_->clbu = 0;
        port_->fb = reinterpret_cast<uint32_t>(fis_); port_->fbu = 0;
        port_->serr = 0xFFFFFFFF;
        port_->is = 0xFFFFFFFF;
        port_->ie = 0;
        start();

        if (!command(ATA_IDENTIFY, 0, 0, 512, false)) return false;
        auto* id = reinterpret_cast<uint16_t*>(bounce_);
        uint64_t n = id[100] | (static_cast<uint64_t>(id[101]) << 16) | (static_cast<uint64_t>(id[102]) << 32);
        if (!n) n = id[60] | (static_cast<uint32_t>(id[61]) << 16);
        sectors = n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(n);
        for (int i = 0; i < 20; ++i) {
            model[i * 2] = static_cast<char>(id[27 + i] >> 8);
            model[i * 2 + 1] = static_cast<char>(id[27 + i] & 0xFF);
        }
        model[40] = 0;
        for (int i = 39; i >= 0 && model[i] == ' '; --i) model[i] = 0;
        return sectors != 0;
    }

    bool read(uint32_t lba, uint32_t count, void* buf) override {
        auto* dst = static_cast<uint8_t*>(buf);
        if (lba + count < lba || lba + count > sectors) return false;
        while (count) {
            uint32_t n = count > BOUNCE_SECTORS ? BOUNCE_SECTORS : count;
            if (!command(ATA_READ_DMA_EXT, lba, n, n * SECTOR, false)) return false;
            memcpy(dst, bounce_, n * SECTOR);
            dst += n * SECTOR; lba += n; count -= n;
        }
        return true;
    }

    bool write(uint32_t lba, uint32_t count, const void* buf) override {
        auto* src = static_cast<const uint8_t*>(buf);
        if (lba + count < lba || lba + count > sectors) return false;
        while (count) {
            uint32_t n = count > BOUNCE_SECTORS ? BOUNCE_SECTORS : count;
            memcpy(bounce_, src, n * SECTOR);
            if (!command(ATA_WRITE_DMA_EXT, lba, n, n * SECTOR, true)) return false;
            src += n * SECTOR; lba += n; count -= n;
        }
        return command(ATA_FLUSH_EXT, 0, 0, 0, false);
    }

private:
    volatile HbaPort* port_;
    CmdHeader* list_ = nullptr;
    void* fis_ = nullptr;
    CmdTable* table_ = nullptr;
    uint8_t* bounce_ = nullptr;

    void stop() {
        port_->cmd &= ~PxCMD_ST;
        for (int i = 0; i < 1000000 && (port_->cmd & PxCMD_CR); ++i) {}
        port_->cmd &= ~PxCMD_FRE;
        for (int i = 0; i < 1000000 && (port_->cmd & PxCMD_FR); ++i) {}
    }
    void start() {
        for (int i = 0; i < 1000000 && (port_->cmd & PxCMD_CR); ++i) {}
        port_->cmd |= PxCMD_FRE;
        port_->cmd |= PxCMD_ST;
    }

    bool command(uint8_t cmd, uint32_t lba, uint32_t count, uint32_t bytes, bool write) {
        for (int i = 0; i < 1000000 && (port_->tfd & 0x88); ++i) {}   // BSY | DRQ
        if (port_->tfd & 0x88) return false;
        port_->is = 0xFFFFFFFF;

        CmdHeader& h = list_[0];
        memset(&h, 0, sizeof(h));
        h.flags = static_cast<uint16_t>(5 | (write ? 1 << 6 : 0));   // 5 dwords of command FIS
        h.prdtl = bytes ? 1 : 0;
        h.ctba = reinterpret_cast<uint32_t>(table_);

        memset(table_, 0, sizeof(CmdTable));
        if (bytes) {
            table_->prdt[0].dba = reinterpret_cast<uint32_t>(bounce_);
            table_->prdt[0].dbc = bytes - 1;
        }
        uint8_t* f = table_->cfis;
        f[0] = 0x27;                 // host-to-device register FIS
        f[1] = 0x80;                 // command
        f[2] = cmd;
        f[4] = static_cast<uint8_t>(lba); f[5] = static_cast<uint8_t>(lba >> 8); f[6] = static_cast<uint8_t>(lba >> 16);
        f[7] = 0x40;                 // LBA mode
        f[8] = static_cast<uint8_t>(lba >> 24);
        f[12] = static_cast<uint8_t>(count); f[13] = static_cast<uint8_t>(count >> 8);

        asm volatile("" ::: "memory");
        port_->ci = 1;
        for (uint32_t i = 0; i < 50000000; ++i) {
            if (!(port_->ci & 1)) break;
            if (port_->is & PxIS_TFES) return false;
        }
        if (port_->ci & 1) return false;
        return !(port_->is & PxIS_TFES) && !(port_->tfd & 0x01);
    }
};

struct ScanCtx { int found; };

bool on_device(const pci::Device& d, void* c) {
    if (d.cls != 0x01 || d.subcls != 0x06 || d.progif != 0x01) return true;
    auto* ctx = static_cast<ScanCtx*>(c);
    uint32_t cmd = pci::read32(d.bus, d.dev, d.fn, 0x04);
    pci::write32(d.bus, d.dev, d.fn, 0x04, cmd | 0x06);       // memory space + bus master
    uint32_t bar5 = pci::read32(d.bus, d.dev, d.fn, 0x24) & ~0xFu;
    if (!bar5) return true;
    auto* hba = reinterpret_cast<volatile HbaMem*>(bar5);
    hba->ghc |= 1u << 31;                                    // AHCI mode
    uint32_t pi = hba->pi;
    for (int i = 0; i < 32; ++i) {
        if (!(pi & (1u << i))) continue;
        volatile HbaPort* port = &hba->ports[i];
        uint32_t ssts = port->ssts;
        if ((ssts & 0x0F) != 3 || ((ssts >> 8) & 0x0F) != 1) continue;   // no device / not active
        if (port->sig != SIG_ATA) continue;                              // ATAPI, port multiplier...
        auto* disk = new AhciDisk(port);
        if (!disk || !disk->setup()) { delete disk; continue; }
        ksnprintf(disk->name, sizeof(disk->name), "sd%d", ctx->found);
        blockdev::add(disk);
        ++ctx->found;
    }
    return true;
}

} // namespace

namespace ahci {
int init() {
    ScanCtx ctx{0};
    pci::scan(on_device, &ctx);
    return ctx.found;
}
}
