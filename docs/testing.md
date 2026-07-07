# Testing

## Running the suite

```powershell
cmake --build build
ctest --test-dir build --output-on-failure
```

Five suites, all passing:

| Suite | Tests | Covers |
|---|---:|---|
| `test_protocol` | 47 | serialization, validation, hostile input, crypto |
| `test_common` | 26 | bounded buffers, metrics, config, paired devices |
| `test_session` | 22 | state machine, adaptive quality |
| `test_transport` | 18 | DNS coding, control framing, media sender |
| `test_pipeline` | 12 | capture backends, encoder discovery |
