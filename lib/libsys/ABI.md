# libsys ABI and API contract

This document defines compatibility rules for the public `libsys` API and
the kernel ABI it uses. It is a design contract for new interfaces and future
cleanup. Existing interfaces remain supported unless an explicit migration
says otherwise.

## 1. Compatibility layers

MyOS has three distinct interfaces:

- **Kernel syscall ABI**: syscall numbers, register arguments, pointed-to
  structures, return values, and error semantics. Once published, a syscall
  number is never reassigned and its meaning is never changed.
- **libsys C API**: public types, function signatures, ownership rules, and
  behavior visible to programs. It hides private syscall layouts and kernel
  implementation details.
- **Userspace service protocols**: messages exchanged with init, appd, logd,
  settings services, and other services. These have their own protocol
  versioning and are not kernel syscall ABI.

A change to one layer must not silently change another.

## 2. General API rules

- Kernel resources are represented by opaque `mx_handle_t` values.
- A handle is a capability: rights belong to the handle, and duplication may
  only preserve or reduce rights.
- Type-specific operations stay type-specific. Do not introduce a universal
  untyped operation dispatcher for all objects.
- Public structures use fixed-width integer fields wherever layout is part of
  an ABI. Native pointers are fine in the C API; syscall structures must have
  an explicitly defined layout.
- Public headers must not expose kernel-private structures, locks, allocators,
  or object implementation details.
- The library must not silently acquire ownership of caller resources unless
  the function contract explicitly says so.

## 3. Syscall evolution

- Existing syscall numbers and meanings are permanent.
- New simple operations may use direct register arguments.
- New operations with several related parameters, optional fields, or likely
  future extension use a versioned argument structure.
- A versioned structure starts with two 32-bit fields: `size` and
  `version`. Version identifies the layout contract; size identifies the
  bytes supplied by the caller.
- For newly designed structures, the kernel accepts a supported version when
  size covers the required prefix for that version. Fields are appended,
  never inserted or reordered. Unknown trailing bytes are ignored. Reserved
  fields must be zero.
- Existing structures that require an exact size remain legacy exceptions
  until explicitly migrated. Their validation semantics must not change as an
  incidental cleanup.
- The kernel validates every user pointer and pointed-to array. Library-side
  checks are convenience checks, not a substitute for kernel validation.

## 4. Results, errors, and output parameters

- Status-returning functions return `MX_OK` or a documented negative
  `MX_ERR_*` value. The library does not modify the C library's `errno`.
- Functions returning a resource through an output handle initialize it to
  `MX_HANDLE_INVALID` before attempting the operation. Functions with two
  output handles reject aliased output pointers.
- Scalar outputs are initialized to zero (or `-1` for an output file
  descriptor); pointer outputs are initialized to NULL. Structure outputs
  are initialized field-by-field to their neutral values.
- Output initialization occurs after validating that the output pointer is
  non-NULL and before any fallible operation.
- List APIs set their output count to zero before reading data. Process wait
  sets its optional exit status to zero unless it successfully observes exit.
- Channel read is an intentional partial-result exception: it reports the
  required byte and handle counts on `MX_ERR_BUFFER_TOO_SMALL`. Other errors
  report zero counts.
- No function may use a valid data value as an undocumented error sentinel.
  Where zero is valid, provide a status-returning form.

## 5. Handles and object operations

- `close`, `duplicate`, and `replace` are generic handle operations.
- Waiting, signaling, and generic inspection apply only where an object's
  contract supports them and the handle has the required right.
- Data and control operations remain named for their object type.
- Rights are checked by the kernel on every operation; userspace pre-checks
  are never authoritative.
- Handle transfer has explicit move/duplicate semantics and failure
  guarantees, documented per operation.
- A new kernel object type must be reflected consistently in kernel type
  definitions, public constants, inspection code, and ABI checks.

## 6. Time and waiting

- `mx_time_t` values are monotonic nanoseconds.
- Durations are signed nanoseconds. Negative timeout means infinite only for
  APIs whose contract explicitly says so; zero means poll/nonblocking.
- Deadline arithmetic must be overflow-safe.
- Wait results and cancellation behavior define what happens when a handle is
  concurrently closed, replaced, or transferred.

## 7. Testing requirements

Every public API addition or ABI change requires relevant checks:

- compile-time equality checks for shared constants and structure layouts;
- tests for success, invalid arguments, missing rights, wrong object type,
  and closed handles;
- tests for output initialization and partial-result behavior;
- compatibility tests for old syscall entry points when a replacement is
  introduced;
- service-protocol tests separately from kernel ABI tests.

`lib/libsys/abi-check.c` is the compile-time guard between public libsys constants
and kernel definitions. Extend it whenever either side gains an ABI-visible
constant or structure.
