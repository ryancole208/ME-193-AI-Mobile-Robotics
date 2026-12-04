"""Quadbot - Linux side entry point.

Builds the LLM and the MCU interface (mock or real), then starts the Brain
(MQTT + command queue + executor, see brain.py).
"""

from arduino.app_bricks.llm import LargeLanguageModel
from arduino.app_utils import App

import config
import prompts
from brain import Brain, log
from mcu import BridgeMCU, MockMCU

if config.RUN_BRIDGE_SMOKE_TEST and not config.MOCK_MCU:
    import smoke_tests
    smoke_tests.bridge_smoke_test()

llm = LargeLanguageModel(
    model=config.LLM_MODEL,
    system_prompt=prompts.SYSTEM_PROMPT,
    temperature=config.LLM_TEMPERATURE,
    max_tokens=config.LLM_MAX_TOKENS,
).with_memory(0)   # no brick history: brain.py sends compact memory itself

mcu = MockMCU(log) if config.MOCK_MCU else BridgeMCU(log)
Brain(mcu, llm).start()

App.run()
