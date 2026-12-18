"""Apply the board changes to a private build copy of QcomBaseband."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / 'package/xigua/UPSTREAM.json'
PATCHES = ROOT / 'patches/modem'
# QcomBaseband dd0199c. Both the pinned source and the original local
# iOS 18 adaptation produce the same private ACIPC/PBL build inputs.
BRIDGE = {
    'coachz_baseband.cpp': ('f49e81794bbf46ae126cfbf3f5d4cf4992334bbcc61857c483f8d5553ab47486',
                            '1ebe74d24fe291893cddab44d0991236c1762264aa3204c6f4e8f60e64a47649'),
    'coachz_bb_sahara.h': ('f333455861e96c1b158a38f0d5e65b671b39d84a860c48b061ee2c9abb828f89',
                           '53e2d852ced72c71ae4b41217a84a40a0922e91933cd79e37b4e2199bfd7ab7b'),
    'coachz_bb_qmux.h': ('ca786da9402bbf11eacfafa47c749aa9e2c13aebfec4a83d7b346947a05da7eb',) * 2,
}


def qcom_source():
    path = Path(os.environ.get('MARBLE_QCOM_BASEBAND',
                               ROOT.parents[1] / 'work/upstream/QcomBaseband-marble')).resolve()
    if not (path / 'baseband/QcomBaseband.h').is_file():
        raise ValueError('Set MARBLE_QCOM_BASEBAND to QcomBaseband dd0199c (see docs/CELLULAR.md)')
    return path


def apply_patch(directory, patch, *options):
    # "git apply" otherwise scopes paths to the enclosing checkout and may
    # silently skip every hunk when TMPDIR is under the board repository.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(directory.resolve().parent))
    for name in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE'):
        env.pop(name, None)
    subprocess.run(['git', 'apply', '--whitespace=error', *options, str(PATCHES / patch)],
                   cwd=directory, check=True, env=env)


def stage_bridge(directory, staging):
    for name, (original, adapted) in BRIDGE.items():
        file = staging / name
        shutil.copyfile(directory / name, file)
        actual = hashlib.sha256(file.read_bytes()).hexdigest()
        if actual == original and original != adapted:
            apply_patch(staging, 'ios18-acipc.patch', '--include=' + name)
        if hashlib.sha256(file.read_bytes()).hexdigest() != adapted:
            raise ValueError(f'Unknown QcomBaseband input: {name}. Expected dd0199c or the marble ACIPC port.')


def stage_xigua(qcom, out):
    """Check every imported file before applying the board-local IMS change."""
    source = Path(os.environ.get('MARBLE_XIGUA', ROOT.parents[1] / 'work/upstream/unixnu-xigua'))
    manifest = json.loads(MANIFEST.read_text())
    vendor = out / 'xigua'
    vendor.mkdir(exist_ok=True)
    for name, record in manifest['files'].items():
        origin = qcom if name == 'LICENSE.coachz' else source
        path = origin / record['path']
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != record['sha256']:
            raise ValueError(f'Unexpected or missing input {path}. See docs/CELLULAR.md')
        shutil.copyfile(path, vendor / name)
    apply_patch(vendor, 'marble-ims-stop.patch')
    bearer = 'XiguaImsDcmBearer.inc'
    if hashlib.sha256((vendor / bearer).read_bytes()).hexdigest() != manifest['files'][bearer]['patched_sha256']:
        raise ValueError('Unexpected staged IMS implementation')
    return vendor


def prepare_bridge(qcom, out):
    vendor = stage_xigua(qcom, out)
    staging = out / 'marble-xigua'
    staging.mkdir(exist_ok=True)
    stage_bridge(qcom / 'baseband', staging)
    for src, dest in (('CommCenterEmbeddedBearer.inc', 'MarbleEmbedded.inc'),
                      ('CommCenterNasState.inc', 'MarbleNasState.inc'),
                      ('CommCenterPowerWake.inc', 'MarblePowerWake.inc'),
                      ('coachz_bb_pdp.cpp', 'MarblePdp.cpp')):
        shutil.copyfile(vendor / src, staging / dest)
    # Only the declarations. The device worker never runs xigua's optional
    # DMS identity and SMSC diagnostics or its verbose trace paths.
    telephony = (vendor / 'CommCenterTelephonyReference.inc').read_text()
    queries = telephony[telephony.index('enum TelephonyReply'):telephony.index('struct TelephonyProbe')]
    (staging / 'MarbleTelQueries.inc').write_text(telephony.splitlines()[0] + '\n' + queries)
    # Keep xigua's subscription confirmation and merged 0x2e lists. The
    # formatter runs separately after the unmodified modem timeline is recorded.
    voice = telephony[telephony.index('enum class VoiceBindingState'):
                      telephony.index('    // QMI VOICE All Call Status TLV')]
    (staging / 'MarbleVoiceBindings.inc').write_text(
        telephony.splitlines()[0] + '\n' + voice.rstrip() + '\n}\n')
    # Reuse the ordinary LTE/NR filter and Eureka presentation from xigua.
    # Apply to the validated QMUX copy only. The board worker owns media and
    # retains the actual network mode, so omit the legacy callback and logs.
    formatter = telephony[telephony.index('    // QMI VOICE All Call Status TLV'):]
    loop = formatter[:formatter.index('        if (!xigua_audio_modem_call_list')]
    adapt = formatter[formatter.index('        call[2] = 0;'):formatter.index('        static unsigned reports;')]
    (staging / 'MarbleVoiceFormatter.inc').write_text(
        telephony.splitlines()[0] + '\nstatic void mvFormatCalls(uint8_t *calls,unsigned sub) {\n' +
        loop + adapt + '        ++native_xigua_call_ui[sub];\n    }\n}\n')
    # Keep the xigua DSDS encoder, PLMN release policy and in-memory EF
    # tracking. Adapt UIM sessions and client lifetimes in the private copy.
    bridge = (vendor / 'coachz_baseband.cpp').read_text()
    def part(begin, end):
        start = bridge.index(begin)
        return bridge[start:bridge.index(end, start)]
    sim = (bridge.splitlines()[0] + '\n' +
           part('static uint8_t bb_iccid[2]', 'static void bb_activation_on_slot_registered(') +
           part('// The activation indication (coachz_bb_data.h)', 'static void bb_activation_on_slot_registered(unsigned sub)\n{') +
           part('static void bb_activation_prov_poll(uint32_t now)\n{', '// Observe physical card presence') +
           part("// CommCenter's own EF_ICCID", '// A private request the bridge answers'))
    (staging / 'MarbleSimState.inc').write_text(sim)
    for name in ('MarbleWdsOwner.inc', 'MarbleNasBridge.inc', 'MarbleTelephony.inc',
                 'MarbleCarrier.inc', 'MarbleLineInfo.inc', 'MarbleCommCenter.inc'):
        shutil.copyfile(ROOT / 'package' / name, staging / name)
    for name in ('xigua-commcenter.patch', 'xigua-bearer.patch', 'marble-transport-counts.patch',
                 'marble-nas-owner.patch', 'marble-nas-bridge.patch',
                 'marble-voice-owner.patch', 'marble-voice-bridge.patch', 'marble-abp-bridge.patch',
                 'marble-sahara-bridge.patch', 'marble-sim-owner.patch', 'marble-sim-bridge.patch',
                 'marble-host-frames.patch', 'marble-uim-view.patch', 'marble-power-wake.patch', 'marble-mfse.patch',
                 'marble-pdc.patch', 'marble-native-voice.patch', 'marble-dds.patch', 'marble-nas-delivery.patch',
                 'marble-call-recovery.patch'):
        apply_patch(staging, name)
    return staging / 'coachz_baseband.cpp'
