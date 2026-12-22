#pragma once

#include <rfl.hpp>
#include <rfl/json.hpp>
#include <chrono>
#include <exception>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace Mcp
{
	enum class ExecutionThread
	{
		CpuThread,
		WorkerThread
	};

	struct ToolOptions
	{
		ExecutionThread execution = ExecutionThread::CpuThread;
		std::chrono::milliseconds timeout{10000};
		bool readOnly = false;
		bool destructive = true;
	};

	template <class T>
	struct ToolReply
	{
		T data;
		std::optional<std::string> png_base64;
	};

	struct ToolResult
	{
		std::string text;
		std::optional<std::string> png_base64;
		bool isError = false;
	};

	ToolResult ToolError(std::string message);

	template <class T>
	ToolResult SerializeResult(const T& result)
	{
		return {rfl::json::write(result), {}, false};
	}

	template <class T>
	ToolResult SerializeResult(const ToolReply<T>& result)
	{
		return {rfl::json::write(result.data), result.png_base64, false};
	}

	class ToolRegistrar
	{
	public:
		using Sink = std::function<void(
			std::string, std::string, std::string, ToolOptions, std::function<ToolResult(std::string_view)>)>;

		explicit ToolRegistrar(Sink sink);

		template <class Args, class Result, class Handler>
		void Register(std::string name, std::string description, Handler handler, ToolOptions options = {})
		{
			auto schema = rfl::json::to_schema<Args, rfl::NoExtraFields>();
			auto invoke = [handler = std::move(handler), name](std::string_view bytes) -> ToolResult {
				const auto parsed = rfl::json::read<Args, rfl::NoExtraFields>(bytes);

				if (!parsed)
				{
					return ToolError("Invalid arguments for " + name + "; check its input schema");
				}

				try
				{
					return SerializeResult(handler(*parsed));
				}
				catch (const std::exception& e)
				{
					return ToolError(e.what());
				}
				catch (...)
				{
					return ToolError("Unhandled tool exception");
				}
			};

			Add(std::move(name), std::move(description), std::move(schema), options, std::move(invoke));
		}

	private:
		void Add(std::string name, std::string description, std::string schema, ToolOptions options,
			std::function<ToolResult(std::string_view)> invoke);

		Sink m_sink;
		std::set<std::string> m_names;
	};
} // namespace Mcp
