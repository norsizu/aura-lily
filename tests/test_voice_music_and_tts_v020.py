from __future__ import annotations

import asyncio
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

from integrations.aura_persona_gateway.voice_turn import (
    SAFE_DAILY_DEVICE_ACTIONS,
    VoiceTurnVerdict,
    device_action_receipt_reply,
    execute_voice_turn,
    extract_device_action_payload,
    is_voice_purchase_or_consume_request,
    parse_device_action_request,
)
from integrations.hermes_lily_cli import gateway

ROOT = Path(__file__).resolve().parents[1]
FIRMWARE_MAIN = ROOT / "firmware" / "esp32" / "main"


def test_parse_safe_daily_device_actions_and_payloads() -> None:
    assert SAFE_DAILY_DEVICE_ACTIONS >= {
        "play_music",
        "pause_music",
        "resume_music",
        "stop_music",
        "next_music",
        "prev_music",
        "set_music_mode",
        "list_music",
        "list_music_folders",
        "get_music_status",
        "set_language",
        "set_volume",
        "get_volume",
        "set_sleep_timeout",
        "get_sleep_timeout",
        "set_scene",
        "ui_control",
    }

    assert parse_device_action_request("播放音乐") == ("play_music", {})
    assert parse_device_action_request("播放周杰伦的晴天") == ("play_music", {"query": "周杰伦的晴天"})
    assert parse_device_action_request("播放助眠文件夹里的晴天") == (
        "play_music",
        {"folder": "助眠", "query": "晴天"},
    )
    assert parse_device_action_request("换一首歌") == ("next_music", {})
    assert parse_device_action_request("上一首") == ("prev_music", {})
    assert parse_device_action_request("暂停播放") == ("pause_music", {})
    assert parse_device_action_request("继续放歌") == ("resume_music", {})
    assert parse_device_action_request("停止放歌") == ("stop_music", {})
    assert parse_device_action_request("切到随机播放") == ("set_music_mode", {"mode": "shuffle"})
    assert parse_device_action_request("单曲循环") == ("set_music_mode", {"mode": "repeat_one"})
    assert parse_device_action_request("顺序播放") == ("set_music_mode", {"mode": "sequential"})
    assert parse_device_action_request("卡里有什么歌") == ("list_music", {})
    assert parse_device_action_request("看看有哪些音乐文件夹") == ("list_music_folders", {})
    assert parse_device_action_request("现在放的是什么歌") == ("get_music_status", {})
    assert parse_device_action_request("音量调到60") == ("set_volume", {"volume": 60})
    assert parse_device_action_request("大声一点") == ("set_volume", {"delta": 15})
    assert parse_device_action_request("小声一点") == ("set_volume", {"delta": -15})
    assert parse_device_action_request("静音") == ("set_volume", {"volume": 0})
    assert parse_device_action_request("现在音量是多少") == ("get_volume", {})
    assert parse_device_action_request("现在休眠时间是多少") == ("get_sleep_timeout", {})
    assert parse_device_action_request("切换成英文") == ("set_language", {"language": "en"})
    assert parse_device_action_request("打开音乐界面") == ("ui_control", {"target": "music"})
    assert parse_device_action_request("打开文件传输界面") == ("ui_control", {"target": "file_transfer"})
    assert parse_device_action_request("返回主界面") == ("ui_control", {"target": "close"})

    assert extract_device_action_payload("set_sleep_timeout", "如果休眠时间调到5分钟会怎样") == {}
    assert parse_device_action_request("如果休眠时间调到5分钟会怎样") is None


def test_shortened_play_music_replies_and_error_receipts() -> None:
    queued_reply = device_action_receipt_reply(
        "play_music",
        {},
        {"action": "play_music", "status": "ok", "queued": True},
    )
    assert queued_reply == "马上播放。"
    assert "长按左键" not in queued_reply

    active_reply = device_action_receipt_reply(
        "play_music",
        {},
        {"action": "play_music", "status": "ok", "detail": {"track": "晴天"}},
    )
    assert active_reply == "已开始播放晴天。"
    assert "长按左键" not in active_reply

    assert (
        device_action_receipt_reply("play_music", {}, {"action": "play_music", "status": "ok"})
        == "已开始播放。"
    )
    assert "传歌" in device_action_receipt_reply(
        "play_music", {}, {"action": "play_music", "status": "failed", "code": "storage_locked"}
    )
    assert "没有在音乐库" in device_action_receipt_reply(
        "play_music", {}, {"action": "play_music", "status": "failed", "code": "track_not_found"}
    )
    assert "Wi-Fi" in device_action_receipt_reply(
        "ui_control",
        {"target": "file_transfer"},
        {"action": "ui_control", "status": "failed", "code": "wifi_required"},
    )


def test_menu_only_purchase_guard() -> None:
    assert is_voice_purchase_or_consume_request("帮我买旗袍") is True
    assert is_voice_purchase_or_consume_request("喂她吃草莓蛋糕") is True
    assert is_voice_purchase_or_consume_request("旗袍多少钱") is False
    assert is_voice_purchase_or_consume_request("草莓蛋糕有什么效果") is False

    res = execute_voice_turn("帮我买旗袍")
    assert res.verdict == VoiceTurnVerdict.SPEAK_NOW
    assert (res.debug or {}).get("decision_path") == "purchase_menu_only"
    assert "按键确认" in res.speak_text
    assert res.continue_listening is False


def test_gateway_maybe_handle_device_action_request(monkeypatch: pytest.MonkeyPatch) -> None:
    async def run() -> None:
        spoken: list[tuple[str, bool, dict]] = []
        dispatched: list[tuple[str, dict]] = []

        async def fake_cancel(state, *, reason: str = "") -> None:
            return None

        async def fake_dispatch(ws, state, action: str, payload: dict) -> dict:
            dispatched.append((action, payload))
            return {"action": action, "status": "ok", "queued": True}

        async def fake_send_dialogue(
            ws, runtime_config, state, text: str, *, ok: bool, transcript: str, voice_turn: dict
        ) -> None:
            spoken.append((text, ok, voice_turn))

        monkeypatch.setattr(gateway, "cancel_bridge_speculative", fake_cancel)
        monkeypatch.setattr(gateway, "dispatch_device_action", fake_dispatch)
        monkeypatch.setattr(gateway, "send_dialogue_and_tts", fake_send_dialogue)

        ws = object()
        cfg = SimpleNamespace()
        state = gateway.TurnState(turn_id=1, device_actions={"play_music", "ui_control"})

        handled = await gateway.maybe_handle_device_action_request(ws, cfg, state, "播放音乐")
        assert handled is True
        assert dispatched == [("play_music", {"state_version": 1})]
        assert spoken[-1][0] == "马上播放。"
        assert spoken[-1][1] is True

        handled_unsupported = await gateway.maybe_handle_device_action_request(ws, cfg, state, "音量调到50")
        assert handled_unsupported is True
        assert spoken[-1][1] is False
        assert "不支持" in spoken[-1][0]

        handled_purchase = await gateway.maybe_handle_device_action_request(ws, cfg, state, "帮我买旗袍")
        assert handled_purchase is True
        assert spoken[-1][2]["decision_path"] == "purchase_menu_only"

    asyncio.run(run())


def test_stepfun_ws_tts_decouples_rx_from_slow_tx(monkeypatch: pytest.MonkeyPatch) -> None:
    async def run() -> None:
        upstream_closed = asyncio.Event()
        slot_released = asyncio.Event()
        tx_chunks: list[bytes] = []

        class FakeSlot:
            def release(self) -> None:
                slot_released.set()

        class FakeStepWs:
            def __init__(self) -> None:
                self._msgs = iter(
                    [
                        json.dumps({"type": "tts.connection.done", "data": {"session_id": "s1"}}),
                        json.dumps({"type": "tts.response.created", "data": {"session_id": "s1"}}),
                        json.dumps({"type": "tts.response.sentence.start", "data": {}}),
                        json.dumps({"type": "tts.response.audio.delta", "data": {"audio": "AAAA" * 20}}),
                        json.dumps({"type": "tts.response.audio.delta", "data": {"audio": "AAAA" * 20}}),
                        json.dumps({"type": "tts.response.audio.done", "data": {}}),
                    ]
                )

            async def send(self, _raw: str) -> None:
                return None

            async def recv(self) -> str:
                return next(self._msgs)

        class FakeConnectCm:
            async def __aenter__(self) -> FakeStepWs:
                return FakeStepWs()

            async def __aexit__(self, *args) -> None:
                upstream_closed.set()

        async def fake_acquire_slot(*, warm: bool = False) -> FakeSlot:
            return FakeSlot()

        async def slow_send_tts_pcm_stream(ws, turn_id, pcm: bytes, **kwargs) -> None:
            tx_chunks.append(pcm)
            await asyncio.sleep(0.03)

        monkeypatch.setattr(gateway, "ws_connect", lambda *a, **kw: FakeConnectCm())
        monkeypatch.setattr(gateway, "_stepfun_ws_tts_acquire_slot", fake_acquire_slot)
        monkeypatch.setattr(gateway, "send_tts_pcm_stream", slow_send_tts_pcm_stream)
        monkeypatch.setattr(gateway, "send_tts_binary", lambda *a, **kw: asyncio.sleep(0))
        monkeypatch.setattr(gateway, "send_json", lambda *a, **kw: asyncio.sleep(0))
        monkeypatch.setattr(gateway, "_stepfun_ws_source_sample_rate", lambda: 16000)
        monkeypatch.setattr(gateway, "_tts_audio_for_device", lambda pcm, source_rate=16000: pcm)
        monkeypatch.setattr(gateway, "TTS_START_HOLD_MS", 0)

        runtime_cfg = SimpleNamespace(
            tts_model="step-tts-2",
            tts_base_url="wss://example.invalid",
            tts_api_key="dummy-key",
            tts_timeout_seconds=5,
        )
        result = await gateway.synthesize_and_stream_stepfun_ws_tts(
            object(), runtime_cfg, 1, "测试长文本", stream_id=1
        )
        assert result.ok is True
        assert len(tx_chunks) == 2
        assert upstream_closed.is_set()
        assert slot_released.is_set()

        upstream_closed.clear()
        slot_released.clear()
        tx_chunks.clear()

        session = await gateway.start_stepfun_ws_tts_session(
            object(), runtime_cfg, 2, stream_id=1, started=0.0
        )
        await session.send_text("长文本段一")
        res2 = await session.finish(is_final=True)
        assert res2.ok is True
        assert len(tx_chunks) == 2
        assert upstream_closed.is_set()
        assert slot_released.is_set()

    asyncio.run(run())


def test_maybe_schedule_voice_reminder_replaces_old_ids(monkeypatch: pytest.MonkeyPatch) -> None:
    async def run() -> None:
        old_task = asyncio.create_task(asyncio.sleep(10))
        gateway._SCHEDULED_REMINDERS.clear()
        gateway._SCHEDULED_REMINDER_INFO.clear()
        gateway._SCHEDULED_REMINDERS["rem-old"] = old_task
        gateway._SCHEDULED_REMINDER_INFO["rem-old"] = {"fire_at": 9999999999.0, "label": "old"}

        async def fake_fire(*_a, **_kw) -> None:
            await asyncio.sleep(10)

        monkeypatch.setattr(gateway, "_fire_voice_reminder", fake_fire)
        monkeypatch.setattr(gateway, "companion_record_reminder", lambda *a, **kw: None)

        gateway.maybe_schedule_voice_reminder(
            None,
            {
                "debug": {
                    "reminder": {
                        "reminder_id": "rem-new",
                        "reschedule_replace_ids": ["rem-old"],
                        "fire_at_epoch": 9999999999.0,
                        "announce_text": "开会了",
                        "label": "开会",
                    }
                }
            },
        )
        await asyncio.sleep(0)
        assert old_task.cancelled()
        assert "rem-old" not in gateway._SCHEDULED_REMINDERS
        assert "rem-new" in gateway._SCHEDULED_REMINDERS
        gateway._SCHEDULED_REMINDERS.pop("rem-new").cancel()
        gateway._SCHEDULED_REMINDER_INFO.pop("rem-new", None)

    asyncio.run(run())


def test_v020_firmware_ui_and_privacy_contracts() -> None:
    cfg = (FIRMWARE_MAIN / "aura_config.h").read_text(encoding="utf-8")
    main_c = (FIRMWARE_MAIN / "main.c").read_text(encoding="utf-8")
    mg_c = (FIRMWARE_MAIN / "minigame" / "minigame_render.c").read_text(encoding="utf-8")
    ws_c = (FIRMWARE_MAIN / "network" / "ws_client.c").read_text(encoding="utf-8")
    file_html = (FIRMWARE_MAIN / "network" / "file_manager.html").read_text(encoding="utf-8")

    assert "#define AURA_DEFAULT_OUTPUT_VOLUME 35" in cfg
    assert "#define AURA_MULTI_TENANT_AUTH 0" in cfg
    assert "AURA_MULTITENANT" not in file_html
    private_host = "inxme" + ".cn"
    assert private_host not in main_c
    assert private_host not in ws_c
    assert private_host not in cfg
    assert (FIRMWARE_MAIN / "audio" / "music_player.c").is_file()
    assert (FIRMWARE_MAIN / "network" / "file_server.c").is_file()
    assert (FIRMWARE_MAIN / "display" / "author_qr.h").is_file()
    assert (FIRMWARE_MAIN / "ui" / "ui_icons.c").is_file()
    assert (FIRMWARE_MAIN / "ui" / "ui_anim_sprites.c").is_file()
    assert "s_about_open" in main_c
    assert "deep_sleep_schedule_load" in main_c
    assert "ui_control" in ws_c
    assert "GAME BOY" in file_html.upper() or "FILE" in file_html.upper()
    assert "mg_draw_main_menu" in mg_c
    assert "mg_draw_about_page" in mg_c
