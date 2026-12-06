"""Check release configuration without building a package or reading the game folder."""
import configparser
import unittest
from pathlib import Path

from make_release_package import clean_ini


class ReleaseDefaults(unittest.TestCase):
    def test_personal_experimental_configuration_cannot_enable_release_networking(self):
        raw = b"\xef\xbb\xbf[Menu]\r\n  Mode =4\r\n[Versus]\r\nExperimental=1\r\n[MasterServer]\r\nEnabled=1\r\nUrl=https://private.invalid\r\nLanAddress=192.168.1.10\r\n[Coop]\r\n  JoinAddress=192.168.1.20\r\n  Peer2=192.168.1.30\r\nPort=29000\r\n"
        cleaned, notes = clean_ini(raw)
        self.assertTrue(cleaned.startswith(b"\xef\xbb\xbf"))
        config = configparser.ConfigParser()
        config.read_string(cleaned.decode("utf-8-sig"))
        self.assertEqual(config["Menu"]["Mode"], "0")
        self.assertFalse(config.has_section("Versus"))
        self.assertFalse(config.has_section("MasterServer"))
        self.assertEqual(config["Coop"]["JoinAddress"], "")
        self.assertEqual(config["Coop"]["Peer2"], "")
        self.assertEqual(config["Coop"]["Port"], "29000")
        self.assertNotIn(b"private.invalid", cleaned)
        self.assertFalse(any("private.invalid" in note for note in notes))

    def test_repository_template_remains_default_off_and_package_omits_service(self):
        path = Path(__file__).resolve().parents[1] / "DS2United.ini"
        raw = path.read_bytes()
        config = configparser.ConfigParser(strict=False, inline_comment_prefixes=(";",))
        config.read_string(raw.decode("utf-8-sig"))
        self.assertEqual(config["MasterServer"]["Enabled"], "0")
        self.assertEqual(config["MasterServer"]["Url"], "")
        self.assertFalse(config.has_section("Versus"))
        cleaned, _ = clean_ini(raw)
        self.assertNotIn(b"[MasterServer]", cleaned)
        self.assertEqual(path.read_bytes(), raw)


if __name__ == "__main__":
    unittest.main()
