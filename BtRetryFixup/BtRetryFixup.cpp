//
//  BtRetryFixup.cpp
//  BtRetryFixup — experimental Lilu plugin; v5 live on Sequoia, Tahoe untested.
//
//  Purpose (single job):
//    In bluetoothd (macOS Sequoia 15.8.5, build 24H350, x86_64), the
//    command-disallowed callback keeps a one-byte counter of consecutive
//    HCI Command Disallowed (0x0C) events and restarts the whole Bluetooth
//    stack (reason=654) when the counter reaches 11:
//
//        10049eb02: 8a 05 50 4f 5c 00    mov  counter(%rip),%al
//        10049eb08: 8d 48 01             lea  0x1(%rax),%ecx
//        10049eb0b: 88 0d 47 4f 5c 00    mov  %cl,counter(%rip)
//        10049eb11: 80 f9 0b             cmp  $0xb,%cl      ; threshold 11
//        10049eb14: 73 3b                jae  restart_path
//
//    On this machine rapportd's periodic Apple Watch connect is rejected
//    with 0x0C every time and bluetoothd retries 11 times in ~33 ms, so
//    every probe kills the stack and drops earbuds/keyboard.  v5 patches
//    BOTH the threshold immediate 0x0b -> 0xff AND the jae restart branch
//    -> nop nop.  Raising the threshold alone failed in real testing
//    (unbounded retry loop reached 255 in ~1s and still restarted), so
//    this path now NEVER restarts: a genuinely dead controller does not
//    self-heal via this branch.  That is the known cost, not fail-closed.
//
//  Safety / fail-closed rules:
//    * The find pattern is the full 41-byte context: the exempt-opcode
//      checks (0x0804/0xfd4d/0xfe06) immediately followed by the counter
//      increment + threshold compare.  RIP-relative displacement bytes
//      are masked out (they are build-specific); every opcode byte must
//      match exactly.
//    * The pattern was verified unique in the 15.8.5 x86_64 slice
//      (slice offset 0x49eaed, page offset 0xaed).  At runtime the patch
//      is applied ONLY if exactly one match is found in the validated
//      page; zero or multiple matches -> no patch, log only.
//    * After patching, the page is re-scanned for the patched pattern
//      (read-back verification) before reporting "applied".
//    * Any macOS update invalidates the pattern assumptions: re-verify
//      uniqueness offline before reusing this plugin on a new build.
//    * Boot-arg -btrfoff disables the plugin entirely (Lilu standard).
//
//  Mechanism: same as BlueToolFixup — route _cs_validate_page via
//  routeMultipleLong and patch bluetoothd pages as they are validated.
//  Load order matters: this kext must load AFTER BlueToolFixup in
//  config.plist Kernel>Add so that its router sits outside BlueToolFixup's
//  in the chain; we call the original (next-in-chain) validator first and
//  patch afterwards, so both plugins' edits land on the same page image
//  and our read-back sees the final bytes.
//

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_user.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>

#define MODULE_SHORT "btrf"

static IOService *serviceInstance = nullptr;
static uint32_t pagesSeen = 0;
static void publishState(const char *state) {
    if (serviceInstance) {
        serviceInstance->setProperty("BtRetryState", state);
        serviceInstance->setProperty("BtRetryPagesSeen", pagesSeen, 32);
    }
}

class EXPORT BtRetryFixup : public IOService {
    OSDeclareDefaultStructors(BtRetryFixup)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(BtRetryFixup, IOService)

IOService *BtRetryFixup::probe(IOService *provider, SInt32 *score) {
    return ADDPR(startSuccess) ? IOService::probe(provider, score) : nullptr;
}

bool BtRetryFixup::start(IOService *provider) {
    if (!IOService::start(provider)) {
        SYSLOG(MODULE_SHORT, "failed to start the parent");
        return false;
    }
    setProperty("VersionInfo", kextVersion);
    serviceInstance = this;
    publishState("started");
    registerService();
    return true;
}

#pragma mark - Patch pattern

// Full context, 41 bytes, bluetoothd 15.8.5 x86_64 slice offset 0x49eaed.
//
//   3d 04 08 00 00 74 54    cmp $0x804,%eax  ; je exempt
//   3d 4d fd 00 00 74 4d    cmp $0xfd4d,%eax ; je exempt
//   3d 06 fe 00 00 74 46    cmp $0xfe06,%eax ; je exempt
//   8a 05 xx xx xx xx       mov counter(%rip),%al
//   8d 48 01                lea 0x1(%rax),%ecx
//   88 0d xx xx xx xx       mov %cl,counter(%rip)
//   80 f9 0b                cmp $0xb,%cl     ; <-- threshold, patched to 0xff
//   73 3b                   jae restart_path
static const uint8_t kThresholdOriginal[] = {
    0x3D, 0x04, 0x08, 0x00, 0x00, 0x74, 0x54,
    0x3D, 0x4D, 0xFD, 0x00, 0x00, 0x74, 0x4D,
    0x3D, 0x06, 0xFE, 0x00, 0x00, 0x74, 0x46,
    0x8A, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x8D, 0x48, 0x01,
    0x88, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x80, 0xF9, 0x0B,
    0x73, 0x3B
};

static const uint8_t kThresholdPatched[] = {
    0x3D, 0x04, 0x08, 0x00, 0x00, 0x74, 0x54,
    0x3D, 0x4D, 0xFD, 0x00, 0x00, 0x74, 0x4D,
    0x3D, 0x06, 0xFE, 0x00, 0x00, 0x74, 0x46,
    0x8A, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x8D, 0x48, 0x01,
    0x88, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x80, 0xF9, 0xFF,   // threshold 11 -> 255
    0x90, 0x90          // jae restart_path -> nop nop: retry loop is unbounded,
                        // 255 was reached in ~1s (397 auto-connection lines),
                        // so the restart branch itself must go (v5)
};

// Mask: 0xFF = must match exactly, 0x00 = wildcard (RIP displacements and
// the bytes we do not want to overwrite).  Used both as find mask and as
// patch mask, so the displacement bytes in the page are left untouched.
static const uint8_t kThresholdMask[] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF
};

static_assert(sizeof(kThresholdOriginal) == sizeof(kThresholdPatched), "patch must be equal length");
static_assert(sizeof(kThresholdOriginal) == sizeof(kThresholdMask), "mask must cover the whole pattern");

#pragma mark - State

static mach_vm_address_t orig_cs_validate {};
static bool armed = false;        // router installed, waiting for bluetoothd pages
static bool applied = false;      // patch written and read-back verified
static bool loggedMiss = false;   // "pattern not seen yet" logged once
static bool loggedAmbiguous = false;

#pragma mark - Page scanning helpers

// Count masked matches of needle in [data, data+size).  Returns the count
// and, when exactly one match exists, its offset via firstOffset.
static size_t countMatches(const uint8_t *data, size_t size,
                           const uint8_t *needle, const uint8_t *mask, size_t needleSize,
                           size_t *firstOffset) {
    size_t count = 0;
    if (size < needleSize)
        return 0;
    for (size_t i = 0; i + needleSize <= size; i++) {
        bool match = true;
        for (size_t j = 0; j < needleSize; j++) {
            if ((data[i + j] & mask[j]) != (needle[j] & mask[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            if (count == 0 && firstOffset)
                *firstOffset = i;
            count++;
        }
    }
    return count;
}

#pragma mark - Patched function

static void patched_cs_validate_page(vnode_t vp, memory_object_t pager, memory_object_offset_t page_offset, const void *data, int *validated_p, int *tainted_p, int *nx_p) {
    // Call the next validator in the chain first (BlueToolFixup and/or the
    // kernel original), then patch the validated page image.  This keeps
    // both plugins' edits on the same page and lets our read-back below
    // observe the final bytes.
    FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);

    // No applied latch: pages can be revalidated with original bytes
    // (eviction / APFS integrity), so patch on every validation.
    char path[PATH_MAX];
    int pathlen = PATH_MAX;
    if (vn_getpath(vp, path, &pathlen) != 0)
        return;
    if (strcmp(path, "/usr/sbin/bluetoothd") != 0)
        return;

    pagesSeen++;
    publishState(applied ? "applied" : "armed-seeing-pages");
    const auto *page = static_cast<const uint8_t *>(data);
    size_t offset = 0;
    size_t hits = countMatches(page, PAGE_SIZE, kThresholdOriginal, kThresholdMask,
                               sizeof(kThresholdOriginal), &offset);

    if (hits == 0) {
        if (!loggedMiss) {
            loggedMiss = true;
            SYSLOG(MODULE_SHORT, "armed: bluetoothd page validated, threshold pattern not seen yet (page_offset=0x%llx)",
                   static_cast<unsigned long long>(page_offset));
        }
        return;
    }
    if (hits > 1) {
        // Fail closed: never guess which hit is the real site.
        if (!loggedAmbiguous) {
            loggedAmbiguous = true;
            SYSLOG(MODULE_SHORT, "refusing to patch: threshold pattern matched %lu times in one page (expected exactly 1)",
                   static_cast<unsigned long>(hits));
        }
        return;
    }

    // Exactly one hit: apply via Lilu's masked find-and-replace so only
    // mask=0xFF bytes are written and RIP displacements stay intact.
    bool ok = KernelPatcher::findAndReplaceWithMask(
        const_cast<void *>(data), PAGE_SIZE,
        kThresholdOriginal, sizeof(kThresholdOriginal),
        kThresholdMask, sizeof(kThresholdMask),
        kThresholdPatched, sizeof(kThresholdPatched),
        kThresholdMask, sizeof(kThresholdMask));
    if (!ok) {
        SYSLOG(MODULE_SHORT, "patch write failed at page offset 0x%lx", static_cast<unsigned long>(offset));
        return;
    }

    // Read-back verification: patched pattern present exactly once and the
    // original threshold byte gone.
    size_t verifyOffset = 0;
    size_t patchedHits = countMatches(page, PAGE_SIZE, kThresholdPatched, kThresholdMask,
                                      sizeof(kThresholdPatched), &verifyOffset);
    if (patchedHits == 1 && verifyOffset == offset) {
        applied = true;
        publishState("applied");
        SYSLOG(MODULE_SHORT, "applied: bluetoothd disallowed threshold 11 -> 255 at page offset 0x%lx (read-back verified)",
               static_cast<unsigned long>(offset));
    } else {
        SYSLOG(MODULE_SHORT, "read-back verification failed (patched hits=%lu), patch state unknown",
               static_cast<unsigned long>(patchedHits));
    }
}

#pragma mark - Plugin start

static void pluginStart() {
    SYSLOG(MODULE_SHORT, "start");
    // Pattern verified only against Sequoia 15.8.5 bluetoothd.  Refuse to
    // arm on anything older; on newer systems the unique-match + read-back
    // gates still apply, but the pattern must be re-verified offline first
    // (see README) — the gates make a stale pattern a no-op, not a hazard.
    if (getKernelVersion() < KernelVersion::Sequoia) {
        SYSLOG(MODULE_SHORT, "not arming: kernel older than Sequoia, pattern not verified for this system");
        return;
    }
    lilu.onPatcherLoadForce([](void *user, KernelPatcher &patcher) {
        KernelPatcher::RouteRequest csRoute = KernelPatcher::RouteRequest("_cs_validate_page", patched_cs_validate_page, orig_cs_validate);
        if (patcher.routeMultipleLong(KernelPatcher::KernelID, &csRoute, 1)) {
            armed = true;
            publishState("armed");
            SYSLOG(MODULE_SHORT, "armed: cs_validate_page routed, waiting for bluetoothd");
        } else {
            SYSLOG(MODULE_SHORT, "failed to route cs validation pages, not armed");
        }
    });
}

// Boot args.
static const char *bootargOff[] {
    "-btrfoff"
};
static const char *bootargDebug[] {
    "-btrfdbg"
};
static const char *bootargBeta[] {
    "-btrfbeta"
};

// Plugin configuration.
PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::Sequoia,
    KernelVersion::Tahoe,
    pluginStart
};
