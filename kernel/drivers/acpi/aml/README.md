# MyOS AML interpreter (initial subset)

The ACPI table driver loads checksum-valid DSDT then SSDTs into an independent
namespace. Each definition block is transactional; an unknown unframed opcode,
malformed encoding, duplicate name or allocation failure rejects the block.
Already loaded blocks remain available. The table mapping must remain valid
for the lifetime of the namespace. Reset and load are boot-time operations only.

The public interface is drivers/aml.h. Evaluation is currently read-only
apart from Local/Arg writes. It supports integer literals, strings, raw
Buffer and Package encodings, scopes, named data, aliases to already defined
objects, methods, integer arithmetic/logic, Store to Local/Arg, If/Else,
While, Return, Break, Continue, and bounded execution. Buffer/resource
helpers expose constant-size buffers and bounded small/large descriptors.
The interpreter does not execute arbitrary firmware hardware accesses.
Field declarations are skipped as bounded packages and constant OperationRegion,
Mutex and Event definitions are opaque. A loaded block is not a declaration of
full ACPI compatibility. Package elements are evaluated only when requested.
Nested calls, lexical nesting, object count and instruction budget are limited.

ACPI poweroff first evaluates the root S5 object. If a definition block failed
to load, the old heuristic can still recover literal S5 values, with package
bounds and checksum validation; it is not a trustworthy replacement for full
namespace semantics.

Not implemented: full AML opcode coverage and reference/object conversion
semantics, dynamic objects and table loading, global namespace mutation,
OperationRegion handlers and fields, mutex/event semantics, predefined OS
objects, _REG/_INI/_STA device initialization, EC, SCI/GPE, notifications,
PCI interrupt routing and power transitions. Do not call _PTS/_WAK or enable
hardware access until those facilities and platform tests are in place.

Host test: CC=clang sh kernel/drivers/acpi/aml/tests/run.sh
