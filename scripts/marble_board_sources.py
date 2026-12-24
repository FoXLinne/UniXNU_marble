"""Generate the common board sources for the UFS-backed boot path."""
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]


def _write_if_changed(path, text):
    if not path.is_file() or path.read_text() != text:
        path.write_text(text)


def prepare_board_sources(out):
    adsp = out / 'MarbleAdsp.cpp'
    original = (DEVICE / 'package/MarbleAdsp.cpp').read_text()
    declaration = 'extern const uint8_t marble_adsp_firmware[];'
    if original.count(declaration) != 1:
        raise RuntimeError('ADSP firmware declaration changed')
    _write_if_changed(adsp, original.replace(declaration, 'extern const uint8_t *marble_adsp_firmware;'))
    resident = out / 'NativeResident.cpp'
    original_resident = (DEVICE / 'package/NativeResident.cpp').read_text()
    resident_source = original_resident.replace('  native_root_block_export_data();\n', '')
    _write_if_changed(resident, resident_source)
    return adsp, resident
