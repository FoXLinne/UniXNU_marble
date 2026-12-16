from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]


def generate(out):
    panel_source=(DEVICE / 'package/MarblePkg/RootDisplay.c').read_text()
    panel_source=panel_source[panel_source.index('STATIC VOID PanelPublishState('):
                              panel_source.index('/* Prefix ABI')]
    panel_source=panel_source.replace('(VOID *)(UINTN)0xae94000','nativeDsi')
    panel_source=panel_source.replace('(VOID *)(UINTN)0xae00000','nativeMdp')
    panel_source=panel_source.replace('(CONST VOID *)(UINTN)0xae94004',
                                      '(CONST VOID *)(nativeDsi+1)')
    panel_source=panel_source.replace('PANEL_MODE_COMMIT *Commit=Context;',
                                      'PANEL_MODE_COMMIT *Commit=(PANEL_MODE_COMMIT *)Context;')
    panel_source=panel_source.replace('gBS->Stall(', 'NativePanelDelay(')
    (out / 'MarblePanelCommands.inc').write_text(panel_source)
