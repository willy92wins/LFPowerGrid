"""Remote controller action sounds belong to the client build.

SEffectManager makes no sound on the server; there it only raised script errors
each time the remote was paired or used. These checks read the action sources;
the Enforce engine itself is out of reach.
"""
from pathlib import Path
import unittest

from enforce_scalar_slice import method

ROOT = Path(__file__).resolve().parents[2]
ACTIONS = [
    ("scripts/4_World/LFPG_ActionActivateRemote.c", "LFPG_INTERCOM_SND_RF_BEEP"),
    ("scripts/4_World/LFPG_ActionPairRemote.c", "LFPG_INTERCOM_SND_KNOB_CLICK"),
]


def problems(text, sound):
    found = []
    if text.count("SEffectManager.PlaySound") != 1:
        found.append("PlaySound calls: %d" % text.count("SEffectManager.PlaySound"))
    client = method(text, "OnExecuteClient") if "OnExecuteClient(" in text else ""
    server = method(text, "OnExecuteServer")
    if ("SEffectManager.PlaySound(" + sound) not in client:
        found.append("client does not play " + sound)
    if "SEffectManager" in server:
        found.append("server asks the engine for a sound")
    if "PlaySound" in server:
        found.append("server plays a sound")
    return found


class RemoteSoundClient(unittest.TestCase):
    def test_sound_is_asked_for_by_the_client_only(self):
        for path, sound in ACTIONS:
            with self.subTest(path=path):
                text = (ROOT / path).read_text(encoding="utf-8")
                self.assertEqual(problems(text, sound), [])

    def test_negative_control_sound_back_in_the_server_method(self):
        path, sound = ACTIONS[0]
        text = (ROOT / path).read_text(encoding="utf-8")
        server_call = "SEffectManager.PlaySound(" + sound + ", action_data.m_MainItem.GetPosition());"
        self.assertEqual(text.count(server_call), 1)
        mutated = text.replace(server_call, "").replace(
            "override void OnExecuteServer(ActionData action_data)\n    {",
            "override void OnExecuteServer(ActionData action_data)\n    {\n        " + server_call)
        self.assertTrue(problems(mutated, sound))


if __name__ == "__main__":
    unittest.main()
