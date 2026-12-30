// SPDX-License-Identifier: BSD-2-Clause-Patent
// Keep XNU's private VM object layout out of IOKit translation units.
#define MACH_KERNEL_PRIVATE 1
#include <mach/mach_types.h>
// The BSD recipe searches bsd/kern before osfmk/kern. Select Mach AST types explicitly.
#include <osfmk/kern/ast.h>
#include <vm/vm_object_xnu.h>
#include <vm/vm_memory_entry.h>

bool gunyahEntryAlone(ipc_port_t entry)
{
  vm_object_t object = vm_convert_port_to_copy_object(entry);
  return object && os_ref_get_count_raw(&object->ref_count) == 1;
}
