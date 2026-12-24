"""Build the project ldid wrapper with an explicit entitlement file for the main executable."""
import importlib.util
import shutil
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from target import DEPLOYMENT_TARGET

def build(out, host=False):
    src = Path(__file__).resolve().parents[2]/'shared/source/scripts/appsync'
    work = out/'signer'
    wrapper = work/'scripts/appsync'
    wrapper.mkdir(parents=True,exist_ok=True)
    for name in ('signer.py','signer-sources.json','ldid-adhoc.patch'):
        shutil.copyfile(src/name,wrapper/name)
    text = (src/'ldid-library.cpp').read_text()
    text = text.replace('unixnu_ldid_sign_bundle(const char *path,', 'installer_sign(const char *path, const char *rights, const char *identifier,')
    a = text.index('    char program[]')
    b = text.index('    int status;',a)
    text = text[:a]+'''    std::string adhoc = std::string("-S") + rights;
    std::string identity = std::string("-I") + identifier;
    char program[] = "ldid", hash[] = "-Hsha256", merge[] = "-M";
    char *arguments[] = {program, hash, merge, &adhoc[0], &identity[0], &target[0], NULL};
'''+text[b:]
    (wrapper/'ldid-library.cpp').write_text(text.replace('unixnu_ldid_main(5,','unixnu_ldid_main(6,'))
    builder = wrapper/'signer.py'
    builder.write_text(builder.read_text().replace('_unixnu_ldid_sign_bundle','_installer_sign'))
    cache = work/'.cache/appsync-signer'
    cache.mkdir(parents=True, exist_ok=True)
    if not (cache/'sources').exists():
        shutil.copytree(src.parents[1]/'.cache/appsync-signer/sources',cache/'sources')
    spec = importlib.util.spec_from_file_location('appsign',builder)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    record = module.build(work/('host.dylib' if host else 'device.dylib'),host=host,
                          target='arm64-apple-macos12.0' if host else 'arm64-apple-ios' + DEPLOYMENT_TARGET)
    return Path(record['cache'])

if __name__ == '__main__':
    import sys
    print(build(Path(__file__).resolve().parents[4]/'outputs/UniXNU_marble/Installer', '--host' in sys.argv))
