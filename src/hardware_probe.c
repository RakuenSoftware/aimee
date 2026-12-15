/* hardware_probe.c: shim over ouroboros/platform/hardware.h. */
#include "hardware_probe.h"
#include <ouroboros/platform/hardware.h>
#include <stdlib.h>

_Static_assert(sizeof(hardware_gpu_t) == sizeof(ouro_hardware_gpu_t),
               "hardware_gpu_t layout mismatch");
_Static_assert(sizeof(hardware_gpu_list_t) == sizeof(ouro_hardware_gpu_list_t),
               "hardware_gpu_list_t layout mismatch");

const char *const HARDWARE_GPU_PROBE_CMD =
    "out=$(nvidia-smi --query-gpu=index,name,memory.total --format=csv,noheader,nounits "
    "2>/dev/null); "
    "if [ -n \"$out\" ]; then echo \"$out\" | awk 'NF{print $0\", nvidia\"}'; else "
    "i=0; for d in /sys/class/drm/card[0-9]*; do "
    "[ -e \"$d/device/vendor\" ] || continue; "
    "[ \"$(cat \"$d/device/vendor\" 2>/dev/null)\" = \"0x1002\" ] || continue; "
    "n=$(cat \"$d/device/product_name\" 2>/dev/null); [ -n \"$n\" ] || n=\"AMD GPU\"; "
    "b=$(cat \"$d/device/mem_info_vram_total\" 2>/dev/null); [ -n \"$b\" ] || b=0; "
    "printf \"%s, %s, %s, amd\\n\" \"$i\" \"$n\" \"$((b/1048576))\"; "
    "i=$((i+1)); done; fi";

int hardware_probe_parse_gpu_csv_list(const char *csv, const char *vendor_hint,
                                      hardware_gpu_list_t *out)
{
   return ouro_hardware_parse_gpu_csv_list(csv, vendor_hint, (ouro_hardware_gpu_list_t *)out);
}

int hardware_probe_list_local(hardware_gpu_list_t *out)
{
   return ouro_hardware_list_local((ouro_hardware_gpu_list_t *)out);
}

int hardware_probe_list_remote(const char *ssh_target, int port, hardware_gpu_list_t *out)
{
   return ouro_hardware_list_remote(getenv("AIMEE_SSH_BIN"), ssh_target, port,
                                    (ouro_hardware_gpu_list_t *)out);
}
