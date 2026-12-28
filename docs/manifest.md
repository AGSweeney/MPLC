# Compiler manifest

`mplc compile <input> -o <output.mplc> --manifest <file.json>`, or `mplc_compile_file_with_manifest`, writes names and source locations beside the package. The package is byte-identical with or without it. A runtime never needs it.

| Member | Content |
|---|---|
| `schema`, `version` | `mplc.manifest`, 1 |
| `abi`, `periodUs`, `dataSize` | as in the package |
| `pous` | `id`, `name`, `kind`, `initializer`, and `codeOffset` and `codeSize` in the CODE section |
| `symbols` | `scope` (POU, empty = global), `name`, `type`, `scalar`, `storage`, `offset`, `size`, `line`; `direction` and the emitted `channel` for I/O; `bit` for `%MX` |
| `elements` | ladder elements: `pou`, `id`, `kind`, `name`, `rung`, `line` |
| `locations` | `[start, end, line, element]`: this code came from that line and ladder element |

- `storage` is `data` (offset in the data segment), `instance` (offset inside a FUNCTION_BLOCK instance) or `block` (offset in the native FB arena). Members of instances are listed as `Instance.Member` with `data` offsets. Native FB members of a FUNCTION_BLOCK have no fixed offset and are left out.
- `line` is the line of the input file, also for PLCopen XML; 0 means unknown.
- Element `id` is the `localId` in the XML. 0 means the file has none, or not a positive one, so the element has no lasting identity. IDs are not checked for duplicates.
- The code of a contact belongs to the contact. The logic joining contacts belongs to the coil or block they drive.
- Code in no location range was added by the compiler, such as the final return.
- The IL front end gives no locations.

`mplc_runtime_last_code_offset` tells where a faulted scan stopped, if the runtime was built with `MPLC_VM_TRACK_LOCATION`. That is off by default because it costs a store per instruction.
