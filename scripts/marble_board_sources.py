"""Generate the common board sources for the UFS-backed boot path."""
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]


def prepare_board_sources(out):
    adsp = out / 'MarbleAdsp.cpp'
    original = (DEVICE / 'package/MarbleAdsp.cpp').read_text()
    declaration = 'extern const uint8_t marble_adsp_firmware[];'
    if original.count(declaration) != 1:
        raise RuntimeError('ADSP firmware declaration changed')
    adsp.write_text(original.replace(declaration, 'extern const uint8_t *marble_adsp_firmware;'))
    resident = out / 'NativeResident.cpp'
    original_resident = (DEVICE / 'package/NativeResident.cpp').read_text()
    resident_source = original_resident.replace('  native_root_block_export_data();\n', '')
    delay_start = resident_source.index('  uint64_t start, now, frequency;')
    delay_end = resident_source.index('  // The resident firmware resumes', delay_start)
    resident_source = resident_source[:delay_start] + resident_source[delay_end:]
    resident.write_text(resident_source)
    return adsp, resident
