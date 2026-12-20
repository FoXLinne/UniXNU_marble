# Rebuilding the marble voice inputs

The stock OS3.0.4.0.VMRCNXM fastboot ROM supplies calibration inputs.
The build produces the MVOICE01 packs locally. Extract the logical
vendor_a EROFS partition from images/super.img. Keep the image, generated
packs, generated C header and calibration data out of source control.

Use an empty output directory on the build disk and the AudioReach
graphservices checkout at 49cabef6adee2939530591220537d563519866dc.
The generator verifies the checkout and the original input digests.
It reads Forte_acdb_cal.acdb and Forte_workspaceFileXml.qwsp under
/etc/acdbdata/Forte. The RVE route also requires the stock neural VAD
model under /etc/acdbdata/nn_vad_models.

```sh
mkdir -p "$OUT/voice" "$OUT/tmp"
export TMPDIR="$OUT/tmp"
for route in single dual rve; do
    python3 scripts/prepare_marble_voice.py "$VENDOR" "$GRAPHSERVICES" \
        "$OUT/voice/$route.pack" --route "$route" || exit 1
done
export MARBLE_VOICE_DIR="$OUT/voice"
shasum -a 256 "$MARBLE_VOICE_DIR"/*.pack
```

| Route | Bytes | Rebuilt SHA-256 |
| --- | ---: | --- |
| single | 65536 | `62a7133ce54113b04184036b78740fbd372905839ea2bebdec3e8df69693732b` |
| dual | 98304 | `869690ef47ecf9379d07ae152b47ef8bdd4c8ed14a1382857c36af76ff1d804a` |
| rve | 98304 | `c79a93d006a32fb8207a24e90ca106c25ed5853a05ef7af8c8304b345a793527` |

All three files matched the existing 24B119 inputs byte for byte.
The generated MarbleVoiceInputs.inc SHA-256 was
`64c0b7167f4a2228b16244603d2934e95f328c819e36ff0bfd144bb8c4d48817`.
This verifies input reproducibility. Call audio needs a separate device test.
