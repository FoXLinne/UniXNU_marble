"""Offline checks for the published marble source inputs."""
import hashlib
import json
from pathlib import Path
import tomllib
import unittest

from export_component_patches import staged_files

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return json.loads((ROOT / name).read_text())


class SourceTests(unittest.TestCase):
    def test_components(self):
        sources = read('source_origins.json')['sources']
        manifest = read('patches/components/manifest.json')
        expected = set()
        for record in sources:
            self.assertTrue((ROOT / record['local']).is_dir(), record['name'])
            if not record['local'].startswith('ios18/sources/'):
                continue
            name = record['name']
            expected.add(name)
            entry = manifest[name]
            self.assertEqual(entry['base'], record['upstream_commit'])
            self.assertEqual(entry['url'], record['upstream_url'])
            self.assertEqual(entry['source'], record['local'])
            current = hashlib.sha256(staged_files(record['local'])).hexdigest()
            self.assertEqual(current, entry['index_sha256'], f'Regenerate {name} patch')
            path = ROOT / 'patches/components' / (name + '.patch')
            if entry['sha256']:
                self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), entry['sha256'])
            else:
                self.assertFalse(path.exists())
        self.assertEqual(set(manifest), expected)

    def test_series(self):
        profile = tomllib.loads((ROOT / 'profiles/ios-18.7.11-22H384.toml').read_text())
        series = ROOT / profile['kernel']['series']
        paths = [(series.parent / line).resolve() for line in series.read_text().splitlines()]
        self.assertTrue(paths)
        self.assertEqual(len(set(paths)), len(paths))
        self.assertEqual(read('profiles/references-22H384.json')['xnu'][1], profile['os']['xnu_revision'])
        for path in paths:
            self.assertTrue(path.is_relative_to(ROOT) and path.is_file(), path)

    def test_feeds(self):
        for source in tomllib.loads((ROOT / 'feeds.toml').read_text())['source']:
            self.assertTrue((ROOT / source['local']).is_dir(), source)


if __name__ == '__main__':
    unittest.main()
