#include "Typed.h"
#include "McpFailure.h"
#include <algorithm>

namespace Mcp
{
	ToolResult ToolError(std::string message)
	{
		return {std::move(message), {}, true};
	}

	ToolRegistrar::ToolRegistrar(Sink sink)
		: m_sink(std::move(sink))
	{
	}

	void ToolRegistrar::Add(std::string name, std::string description, std::string schema, ToolOptions options,
		std::function<ToolResult(std::string_view)> invoke)
	{
		const bool valid =
			!name.empty() && name.size() <= 128 && std::all_of(name.begin(), name.end(), [](unsigned char ch) {
				return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
			           ch == '-' || ch == '.';
			});

		if (!valid)
		{
			throw Failure("Invalid tool name");
		}

		if (!invoke)
		{
			throw Failure("Missing tool handler");
		}

		if (options.timeout.count() <= 0)
		{
			throw Failure("Timeout must be positive");
		}

		if (schema.empty())
		{
			throw Failure("Missing tool schema");
		}

		if (!m_names.insert(name).second)
		{
			throw Failure("Duplicate tool: " + name);
		}

		m_sink(std::move(name), std::move(description), std::move(schema), options, std::move(invoke));
	}
} // namespace Mcp
