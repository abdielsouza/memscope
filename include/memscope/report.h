#ifndef MEMSCOPE_REPORT_H
#define MEMSCOPE_REPORT_H

#include "memscope/shared_report.h"

#include <stdio.h>

/** Print the human-readable report and the target process exit code to stdout. */
void    report_print(const SharedReport *report, int exit_code);

/**
 * Serialize the report as the versioned JSON schema to output.
 *
 * Returns 0 on success and -1 if arguments, allocation, serialization, or
 * stream output fail. The caller is responsible for adding any desired
 * trailing newline.
 */
int     report_write_json(const SharedReport *report, int exit_code, FILE *output);

#endif