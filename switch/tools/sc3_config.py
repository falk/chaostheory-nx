"""Generate the single-player overlay shared by Docker and native builds."""
from pathlib import Path
import hashlib
import json
import os
import sys
import tomllib


def overlay(sdk, output):
    sys.path.insert(0, str(sdk / 'tools/recomp'))
    from switch_config import configure

    source = Path('config/sc3.toml')
    native = [Path(p) for p in ('src', 'switch/headless', 'switch/deko3d')]
    text = configure(source, output, native, rep=True, opt_in_leaves=True)
    config = tomllib.loads(source.read_text())
    xbe = config['xbe']
    # Preserve custom partitioning, dispatch instrumentation and leaf settings.
    if (os.getenv('CT_HOT', '1') == '1' and not xbe.get('inline_leaf')
            and 'hot_functions' not in xbe and xbe.get('icall_cache', True)
            and not xbe.get('icall_profile') and 'icall_target' not in config):
        hot = Path('config/sc3-hot.txt')
        text += f'# hot list {hashlib.sha256(hot.read_bytes()).hexdigest()}\n'
        text += 'hot_functions = "../config/sc3-hot.txt"\nicall_cache = true\n'
        # ARM64 can use the displacement in the load/store itself. The SDK
        # relies on the low and high 64 KiB of guest address space being unused.
        if (xbe.get('title') == 0x55530038 and xbe.get('entry') == 0x2D0CD
                and 'disp_fold' not in xbe):
            text += 'disp_fold = true\n'
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(text)


def matches(generated, profile, folded_only=False):
    # The current symbol generator includes five more unresolved stubs than
    # older configs. Both maps have exactly the same translated hot bodies.
    mapping = hashlib.sha256((generated / 'x86_func_mapping.cpp').read_bytes()).hexdigest()
    if mapping not in (profile['mapping_sha256'], profile['fresh_mapping_sha256']):
        return False
    digest = hashlib.sha256()
    for path in sorted(generated.glob('x86_recomp.hot.*.cpp')):
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    if folded_only:
        return digest.hexdigest() == profile.get('folded_hot_sha256')
    return digest.hexdigest() in (profile['hot_sha256'], profile.get('folded_hot_sha256'))


def recognized(source):
    # The US single-player executable the profile was measured on.
    if not source.is_file():
        return False
    xbe = tomllib.loads(source.read_text()).get('xbe', {})
    return xbe.get('title') == 0x55530038 and xbe.get('entry') == 0x2D0CD


def check(generated, profile, source, folded_only=False, allow_custom=False):
    # An SDK update can change the function map while the hot code stays the
    # same. Dropping the optimizations silently would look like a slowdown.
    found = matches(generated, profile, folded_only)
    if not found and recognized(source) and not allow_custom:
        mapping = hashlib.sha256((generated / 'x86_func_mapping.cpp').read_bytes()).hexdigest()
        raise SystemExit(
            'The SC3 translation does not match config/sc3-indirect.json, so the hot call pass cannot run '
            f'(function map {mapping}).\nAfter an SDK update, check the hot partitions and update the hashes. '
            'For a custom translation, set CT_ALLOW_CUSTOM=1 to build without the pass.')
    return found


if __name__ == '__main__':
    if sys.argv[1] in ('--matches', '--matches-folded'):
        profile = json.loads(Path(sys.argv[3]).read_text())
        source = Path(sys.argv[3]).with_name('sc3.toml')
        print(int(check(Path(sys.argv[2]), profile, source, sys.argv[1] == '--matches-folded',
                        os.getenv('CT_ALLOW_CUSTOM') == '1')))
    else:
        overlay(Path(sys.argv[1]), Path(sys.argv[2]))
