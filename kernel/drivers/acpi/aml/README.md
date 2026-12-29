# MyOS AML interpreter (initial subset)

The ACPI table driver loads checksum-valid DSDT then SSDTs into an independent
namespace. Each definition block is transactional; an unknown unframed opcode,
malformed encoding, duplicate name or allocation failure rejects the block.
Already loaded blocks remain available. The table mapping must remain valid
for the lifetime of the namespace. Reset and load are boot-time operations only.

The public interface is drivers/aml.h. Default evaluation is read-only apart from Local/Arg writes. Explicit
aml_evaluate_io calls can access integer Field objects through a caller-owned
region handler; the default ACPI boot path does not install one. It supports integer literals, strings, raw
Buffer and Package encodings, scopes, named data, aliases to already defined
objects, methods, integer arithmetic/logic, Store to Local/Arg, If/Else,
While, Return, Break, Continue, and bounded execution. Buffer/resource
helpers expose constant-size buffers and bounded small/large descriptors.
OperationRegion operands support integer constants and previously declared
integer names. Field supports AnyAcc (byte), Byte/Word/DWord/QWord access,
reserved bits, access changes, and Preserve/WriteAsOnes/WriteAsZeros. LockRule,
BufferAcc, connection protocols, and wider-than-integer fields fail explicitly.
IndexField and BankField are still skipped; Mutex and Event are opaque.
A platform handler must enforce region ownership and serialize accesses; no
unrestricted physical-memory or port-I/O backend is registered. The kernel
adapter drivers/acpi_region.h provides explicit grants for SystemMemory
(existing MMIO mapping), SystemIO (port range), and PCI_Config (specific
pci_dev_t and offset range). No grants are automatically created from firmware;
PCI namespace-to-device binding and platform resource ownership are pending. A loaded block is not a declaration of
full ACPI compatibility. Package elements are evaluated only when requested.
Nested calls, lexical nesting, object count and instruction budget are limited.

ACPI poweroff first evaluates the root S5 object. If a definition block failed
to load, the old heuristic can still recover literal S5 values, with package
bounds and checksum validation; it is not a trustworthy replacement for full
namespace semantics.

Not implemented: full AML opcode coverage and reference/object conversion
semantics, dynamic objects and table loading, global namespace mutation,
automatic platform OperationRegion binding, IndexField/BankField, mutex/event semantics, predefined OS
objects, _REG/_INI/_STA device initialization, EC, SCI/GPE, notifications,
PCI interrupt routing and power transitions. Do not call _PTS/_WAK or enable
hardware access until those facilities and platform tests are in place.

Host test: CC=clang sh kernel/drivers/acpi/aml/tests/run.sh

## Initial power supply integration

Device enumeration distinguishes Device from Scope. The power driver uses
_HID/_CID, _STA, _BIX/_BIF, _BST and _PSR; ECDT or simple _CRS binds one
port-I/O EC (PNP0C09). EC access requires SCI_EN already set and rejects
Global Lock sharing, unsupported region ownership, and timeouts.
_REG and _Qxx execution may use explicitly enabled integer namespace stores.
_OSI answers false rather than claiming Windows compatibility.
Notify is deferred through the power cache. Experimental boot option
acpi_ec_sci=1 allows a single legacy EC GPE with explicit level/low routing,
only if all other fixed/GPE sources are disabled. No automatic SCI mode
takeover, full GPE dispatcher, or broad _INI is performed.

The system object reports cached MX_INFO_POWER_SUPPLIES. powerd polls and
exposes a read-only service through libpower; shell shows battery percentage,
AC state, estimated time and health. Profiles are recommendations only.
Unknown data is represented explicitly. Dynamic packages, Index references,
BankField/IndexField, full AML synchronization and broad firmware support
remain unfinished. A rejected definition block is not partially executed.

Firmware diagnostics report the failing declaration's table-relative byte offset, opcode and enclosing namespace scope in dmesg. The loader accepts constant module-level If/Else and side-effect-free integer arithmetic in OperationRegion operands. Unsupported declarations still roll back their entire definition block; no arbitrary AML is executed during loading.

The Acer firmware compatibility path recognizes Field-dependent region addresses, known method calls, DerefOf(Index(...)), Create*Field, IndexField and BankField declarations structurally. Dynamic regions remain inaccessible and indirect/buffer fields are opaque. Unknown hardware-dependent module If/Else blocks are left unexecuted, counted, and logged as partial initialization. A loaded table is not necessarily fully initialized.

For local testing of real firmware, run `CC=clang sh kernel/drivers/acpi/aml/tests/run.sh /absolute/path/DSDT.dat /absolute/path/SSDT.dat ...` in definition-block order. The host harness validates each ACPI header/checksum and prints diagnostics without registering any hardware backend. Do not commit raw machine firmware tables.

Method-local Name declarations (simple NameSeg), local materialized packages, VarPackage, Index references and DerefOf support the battery-like integer package pattern. All temporary objects are bounded and freed at the outer evaluation boundary. The integer-package copy-out API is used by the power supply driver, including nested method returns. Global package mutation, buffer fields, general references and arbitrary dynamic namespace objects remain unsupported. Method scope now starts at the method's full path, matching parent-prefix lookup in firmware.

## Evaluation-local buffers and conversions

Method-local Buffer objects, including dynamic sizes, use a bounded 64 KiB
arena shared by nested evaluations. CreateBit/Byte/Word/DWord/QWordField
and CreateField support evaluation-local buffers with integer-sized fields.
Index can reference a byte in an owned buffer. Bounds and integer-width
checks precede writes. Firmware-owned global buffers and module-level
BufferField declarations remain read-only/opaque respectively.

Explicit ToInteger, ToBuffer and ToString conversions support integers,
strings and buffers as appropriate. ToDecimalString and ToHexString
support integer/string sources; buffer-to-delimited-string conversions
are still unsupported. No general implicit conversion is claimed.
aml_evaluate_bytes copies strings/buffers out of the evaluation; the
legacy evaluation API rejects owned objects instead of exporting dangling
pointers. Allocation tests cover success and failure paths.
