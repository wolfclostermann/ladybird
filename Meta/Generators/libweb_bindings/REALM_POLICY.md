# LibWeb binding realm policy

Generated bindings make one explicit realm decision per IDL member.

- Instance operations and attributes default to the validated receiver realm
  (`this_object_realm`). This realm is used for implementation calls,
  JavaScript return-value wrapping, and promise creation for promise-typed
  members. Exceptions, and the promises a promise-typed member rejects with
  them, are created in the caller/current realm, as WebIDL specifies.
- Generated pair-iterable, async-iterable, maplike, and setlike helpers use the
  receiver realm for iterator/container creation and wrapped values.
- Static operations, constructors, and namespace members use the caller/current
  realm because there is no receiver.
- A `[Default]` `toJSON()` creates its result object in the caller/current
  realm, as WebIDL specifies. Attribute values are still converted in the
  receiver realm.
- `[RealmFreeConstructor]` marks an `[ImplementedInBindings]` constructor whose
  custom binding helper does not need the current realm. The generated
  constructor still uses the caller/current realm for WebIDL conversions,
  exception wrapping, wrapper allocation, and prototype selection; only the
  implementation helper call omits the realm argument.
- `[NeedsCallerRealm]` is the single opt-out for an instance member whose
  Web-facing result or implementation algorithm is specified to use the
  caller/current realm. Getter/setter-specific caller-realm annotations are not
  used; an attribute-level `[NeedsCallerRealm]` applies to the generated
  accessor(s).

The shared generator entry point is
`Meta/Generators/libweb_bindings/realms.py::member_realm_expr()`. New generated
member code should use that helper instead of spelling ad-hoc realm policy in
individual emitters.

Current `[NeedsCallerRealm]` opt-out categories:

- WebAssembly JS API objects and namespace functions: JS-API algorithms create
  ArrayBuffers, typed arrays, and promises in the caller realm.
- Promise/body/fetch/cache/credential/permission/gamepad/media APIs:
  promise capability and result object allocation is caller-observable.
- Structured serialization APIs (`postMessage`, `History`, `Navigation`
  state): cloning/deserialization is defined against the caller/current realm.
- APIs that consume caller JS callbacks/constructors or objects as policy
  inputs (`CustomElementRegistry`, Trusted Types, keyframes, CSS property
  registration).
- Explicit WPT/spec carve-outs kept as caller-realm behavior, including
  `SourceBuffer.buffered` and `AbortSignal.abort()`/`timeout()`.

For `WindowProxy` receivers, `this_object_realm` is the proxy's own realm:
main-world proxies follow their `[[Window]]` realm, while non-main-world
proxies stay in their own realm.

## Cross-world values

A realm belongs to a wrapper world: the main world, or an isolated world such
as an extension's content scripts. The worlds share the DOM but never JS
values. A function of another world compiles code in that world's realm
through its constructor, so one value that crosses is a way into the world.

- Members check their receiver: calling a member of one world on a wrapper of
  another throws a `TypeError` (`Bindings::check_receiver_world`, in the
  generated `impl_from`).
- Values should be created in the realm of the script that sees them: the
  receiver realm above, or for a callback, `CallbackType::callback_realm`.
- Every JS-typed value the bindings return (`any`, `object`, callbacks,
  promises, buffer sources, and these nested in sequences, records,
  dictionaries and unions, plus `[ReturnsJSValue]`) passes through
  `Bindings::value_for_world(realm, value)` (`Bindings/CrossWorld.h`). It
  rewraps wrappers, follows promises, drops functions and copies the rest for
  the target world. It is a backstop for values stored in shared objects; it
  costs a flag check for pages without isolated worlds.
