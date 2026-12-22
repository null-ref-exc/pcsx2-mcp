// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace Pad
{
	// CPU-thread state shared by normal input producers and an optional automation
	// owner. Keeping normal input current avoids stuck/stale controls on release.
	class InputOverride
	{
	public:
		template <typename Apply>
		void SetNormal(std::uint32_t binding, float value, Apply apply)
		{
			m_normal[binding] = value;
			if (!m_active)
				apply(binding, value);
		}

		template <typename Apply>
		void SetOverride(const std::vector<std::uint32_t>& bindings,
			const std::optional<std::vector<std::pair<std::uint32_t, float>>>& values, Apply apply)
		{
			m_active = values.has_value();
			for (auto binding : bindings)
			{
				const auto it = m_normal.find(binding);
				apply(binding, m_active || it == m_normal.end() ? 0.0f : it->second);
			}
			if (values)
				for (const auto& [binding, value] : *values)
					apply(binding, value);
		}

	private:
		std::map<std::uint32_t, float> m_normal;
		bool m_active = false;
	};
} // namespace Pad
