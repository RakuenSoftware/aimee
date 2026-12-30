#ifndef AIMEE_TOOLS_OSV_API_H
#define AIMEE_TOOLS_OSV_API_H

/* Stage 4: OSV package-manager target inference and malware advisory check
 * served by the Go tools module. Kept in a dedicated header so module_api.h
 * stays byte-identical for the prebuilt memory bundle fingerprint. */
#define AIMEE_TOOLS_EVENT_OSV_CHECK 6916u
#define AIMEE_TOOLS_STAGE_OSV_CHECK 4u

#endif
