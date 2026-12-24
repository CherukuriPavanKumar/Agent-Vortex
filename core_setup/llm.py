from functools import lru_cache
from pathlib import Path
from typing import Any, TypeVar

import json
import os
import yaml

import openai
from dotenv import load_dotenv
from langchain_core.exceptions import OutputParserException
from langchain_openai import ChatOpenAI
from langchain_openai.chat_models.base import OpenAIRefusalError
from langchain_core.messages import BaseMessage
from pydantic import BaseModel, ValidationError

load_dotenv()

_CONFIG_PATH = (
    Path(__file__).parent.parent
    / "config.yaml"
)

# Defaults used when a key is missing from config.yaml.
_STRUCTURED_OUTPUT_METHOD = "json_schema"
_STRUCTURED_OUTPUT_RETRIES = 1

SchemaT = TypeVar("SchemaT", bound=BaseModel)

# Exceptions meaning "the model answered, but not with a valid object".
# With method="json_schema", ChatOpenAI validates the schema *inside* the
# API call (OpenAI SDK chat.completions.parse / stream final completion),
# so invalid JSON surfaces as a pydantic ValidationError raised by the
# model call itself, not as a parser-stage parsing_error. Truncated or
# filtered output and refusals are treated the same way. In streaming mode
# (used under astream_events, i.e. the SSE API) the SDK parses partial
# JSON with jiter, which raises a plain ValueError on non-JSON output, so
# ValueError is included (ValidationError and JSONDecodeError subclass it).
_PARSE_EXCEPTIONS: tuple[type[BaseException], ...] = (
    ValidationError,
    json.JSONDecodeError,
    ValueError,
    OutputParserException,
    OpenAIRefusalError,
    openai.LengthFinishReasonError,
    openai.ContentFilterFinishReasonError,
)


class StructuredOutputError(Exception):
    """
    Raised when a structured LLM call cannot produce a valid object.

    kind:
      - "parse":    the model replied, but the output never validated
                    against the schema (after bounded retries).
      - "provider": the API call itself failed (network, auth, rate
                    limit, unsupported response_format, ...). Transient
                    errors are already retried by the OpenAI client
                    (llm.max_retries) before this is raised.
    """

    def __init__(self, kind: str, message: str):
        super().__init__(message)
        self.kind = kind


@lru_cache(maxsize=1)
def load_config() -> dict:
    """
    Parsed config.yaml, read once per process (config is not hot-reloaded;
    get_llm() was already cached the same way). Treat the result as
    read-only.
    """
    return yaml.safe_load(
        _CONFIG_PATH.read_text()
    )


def get_config_section(name: str) -> dict[str, Any]:
    """Return a top-level config.yaml section, or {} if it is absent."""
    try:
        section = load_config().get(name)
    except FileNotFoundError:
        return {}
    return section if isinstance(section, dict) else {}


@lru_cache(maxsize=1)
def get_llm() -> ChatOpenAI:
    config = load_config()["llm"]

    return ChatOpenAI(
        model=config["model"],
        api_key=os.environ[
            "OPENROUTER_API_KEY"
        ],
        base_url="https://openrouter.ai/api/v1",
        temperature=config["temperature"],
        timeout=config["timeout"],
        # Transport-level retries (connection errors, 429, 5xx) with
        # exponential backoff, handled by the OpenAI SDK.
        max_retries=config.get("max_retries", 2),
    )


async def invoke(
    messages: list[BaseMessage],
    tools=None,
):
    llm = get_llm()

    if tools:
        llm = llm.bind_tools(tools)

    return await llm.ainvoke(messages)


async def structured_invoke(
    messages: list[BaseMessage],
    schema: type[SchemaT],
) -> SchemaT:
    """
    Invoke the LLM with a structured-output schema.

    Parse/validation failures (whether reported by the output parser or
    raised by the model call itself) are retried up to
    llm.structured_output_retries extra times. Provider failures are
    not retried here (the OpenAI client already retried them).

    Raises StructuredOutputError if no valid object can be produced.
    """
    config = get_config_section("llm")
    method = config.get(
        "structured_output_method",
        _STRUCTURED_OUTPUT_METHOD,
    )
    retries = max(
        0,
        int(config.get(
            "structured_output_retries",
            _STRUCTURED_OUTPUT_RETRIES,
        )),
    )

    runnable = get_llm().with_structured_output(
        schema,
        method=method,
        include_raw=True,
    )

    last_error = "unknown error"

    for _ in range(retries + 1):
        try:
            result = await runnable.ainvoke(messages)
        except _PARSE_EXCEPTIONS as e:
            last_error = f"{type(e).__name__}: {e}"
            continue
        except Exception as e:
            raise StructuredOutputError(
                "provider",
                f"{type(e).__name__}: {e}",
            ) from e

        parsed = result.get("parsed")
        if isinstance(parsed, schema):
            return parsed

        parsing_error = result.get("parsing_error")
        last_error = (
            f"{type(parsing_error).__name__}: {parsing_error}"
            if parsing_error
            else "model returned no structured output"
        )

    raise StructuredOutputError("parse", last_error)


async def health_check():
    response = await get_llm().ainvoke(
        "Reply with exactly: OK"
    )

    return response.content
