#include "pch.h"
#include "McpEmulator.h"
#include "pcsx2/VMManager.h"
#include "pcsx2/Host.h"
#include "pcsx2/MTGS.h"
#include "pcsx2/CDVD/CDVDcommon.h"
#include "pcsx2/Achievements.h"
#include "pcsx2/Recording/InputRecording.h"
#include "pcsx2/SIO/Pad/Pad.h"
#include "pcsx2/SIO/Pad/PadBase.h"
#include "common/Image.h"
#include "common/Error.h"
#include <filesystem>
#include <fstream>
#include <condition_variable>
#include <thread>

namespace Mcp
{
	namespace
	{
		std::filesystem::file_status FileStatus(const std::filesystem::path& path)
		{
			std::error_code error;

			const auto status = std::filesystem::status(path, error);
			if (error && error != std::errc::no_such_file_or_directory && error != std::errc::not_a_directory)
			{
				throw Mcp::Failure("Cannot inspect file: " + error.message());
			}

			return status;
		}

		std::string AbsolutePath(const std::string& value, bool mustExist, bool overwrite = false)
		{
			if (value.find('\0') != std::string::npos)
			{
				throw Mcp::Failure("Path contains NUL");
			}

			auto path = std::filesystem::u8path(value);
			if (!path.is_absolute())
			{
				throw Mcp::Failure("Path must be absolute");
			}

			if (mustExist && !std::filesystem::is_regular_file(FileStatus(path)))
			{
				throw Mcp::Failure("File does not exist");
			}

			if (!mustExist)
			{
				if (!std::filesystem::is_directory(FileStatus(path.parent_path())))
				{
					throw Mcp::Failure("Output directory does not exist");
				}

				if (std::filesystem::exists(FileStatus(path)) && !overwrite)
				{
					throw Mcp::Failure("Output exists; set overwrite=true");
				}
			}

			const auto preferred = path.make_preferred().u8string();
			return {reinterpret_cast<const char*>(preferred.data()), preferred.size()};
		}

		std::string Base64(const std::vector<u8>& bytes)
		{
			static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

			std::string out;
			out.reserve((bytes.size() + 2) / 3 * 4);

			for (size_t i = 0; i < bytes.size(); i += 3)
			{
				unsigned value = unsigned(bytes[i]) << 16;

				if (i + 1 < bytes.size())
				{
					value |= unsigned(bytes[i + 1]) << 8;
				}

				if (i + 2 < bytes.size())
				{
					value |= bytes[i + 2];
				}

				out += alphabet[value >> 18];
				out += alphabet[(value >> 12) & 63];
				out += i + 1 < bytes.size() ? alphabet[(value >> 6) & 63] : '=';
				out += i + 2 < bytes.size() ? alphabet[value & 63] : '=';
			}

			return out;
		}
		
		const std::map<std::string, std::pair<std::string, std::string>> Axes = {
			{"left_x", {"LLeft", "LRight"}},
			{"left_y", {"LUp", "LDown"}}, 
			{"right_x", {"RLeft", "RRight"}}, 
			{"right_y", {"RUp", "RDown"}}
		};

		class EmulatorBackend final : public ControlBackend
		{
		public:
			explicit EmulatorBackend(Frontend frontend)
				: m_frontend(std::move(frontend))
				, m_encoder([this] {
					for (;;)
					{
						std::function<void()> work;

						{
							std::unique_lock lock(m_mutex);
							m_ready.wait(lock, 
								[&] { 
									return m_closing || !m_work.empty(); 
								}
							);

							if (m_work.empty() && m_closing)
							{
								return;
							}

							work = std::move(m_work.front());
							m_work.pop_front();
						}

						work();
					}
				})
			{
			}

			~EmulatorBackend() override
			{
				ShutdownWorkers();
			}

			void Detach() override
			{
				m_pending = {};
				m_frontend = {};
			}

			void ShutdownWorkers() override
			{
				{
					std::lock_guard lock(m_mutex);
					m_closing = true;
				}

				m_ready.notify_all();

				if (m_encoder.joinable())
				{
					m_encoder.join();
				}
			}

			VmStatus Status() override
			{
				const char* name = "unknown";
				switch (VMManager::GetState())
				{
					case VMState::Shutdown:
						name = "shutdown";
						break;
					case VMState::Initializing:
						name = "initializing";
						break;
					case VMState::Running:
						name = "running";
						break;
					case VMState::Paused:
						name = "paused";
						break;
					case VMState::Resetting:
						name = "resetting";
						break;
					case VMState::Stopping:
						name = "stopping";
						break;
				}

				return {
					name, 
					{
						VMManager::GetTitle(false), 
						VMManager::GetDiscSerial(), 
						VMManager::GetDiscPath()
					},
					VMManager::GetTargetSpeed(), 
					VMManager::GetLimiterMode() == LimiterModeType::Unlimited
				};
			}

			bool Running() override
			{
				return VMManager::GetState() == VMState::Running;
			}

			std::vector<ControllerInfo> Controllers() override
			{
				std::vector<ControllerInfo> result;

				for (u32 i = 0; i < Pad::NUM_CONTROLLER_PORTS; i++)
				{
					const auto* pad = Pad::GetPad(static_cast<u8>(i));

					ControllerInfo info;
					info.id = i;
					info.connected = pad && Pad::HasConnectedPad(static_cast<u8>(i));

					if (pad)
					{
						const auto& ci = pad->GetInfo();
						info.type = ci.name;
						for (const auto& bind : ci.bindings)
						{
							if (bind.bind_type == InputBindingInfo::Type::Button)
							{
								info.buttons[bind.name] = pad->GetType() == Pad::ControllerType::DualShock2;
							}
						}

						for (const auto& [axis, halves] : Axes)
						{
							if (ci.GetBindIndex(halves.first) && ci.GetBindIndex(halves.second))
							{
								info.axes.push_back(axis);
							}
						}
					}

					result.push_back(std::move(info));
				}

				return result;
			}

			std::vector<SaveSlotInfo> SaveStates() override
			{
				std::vector<SaveSlotInfo> slots;

				for (int slot = 1; slot <= VMManager::NUM_SAVE_STATE_SLOTS; slot++)
				{
					const auto path = VMManager::GetSaveStateFileName(
						VMManager::GetDiscSerial().c_str(), 
						VMManager::GetDiscCRC(), 
						slot);

					slots.push_back({
						static_cast<unsigned>(slot),
						path,
						std::filesystem::is_regular_file(FileStatus(std::filesystem::u8path(path)))});
				}

				return slots;
			}

			std::string CheckInput() override
			{
				if (Achievements::IsHardcoreModeActive())
				{
					return "Automation input/frame advance is unavailable in Hardcore mode";
				}

				if (g_InputRecording.isActive())
				{
					return "Automation input is unavailable during input recording/playback";
				}

				return {};
			}

			void ApplyInput(unsigned controller, const std::optional<InputState>& state) override
			{
				if (!state)
				{
					Pad::SetInputOverride(controller, std::nullopt);
					return;
				}

				auto* pad = Pad::GetPad(static_cast<u8>(controller));
				if (!pad || !Pad::HasConnectedPad(static_cast<u8>(controller)))
				{
					return;
				}

				const auto& ci = pad->GetInfo();
				std::vector<std::pair<u32, float>> values;

				auto push = [&](const std::string& name, float value) {
					for (const auto& bind : ci.bindings)
					{
						if (name == bind.name)
						{
							values.emplace_back(bind.bind_index, value);
							return;
						}
					}
				};

				for (const auto& [name, value] : state->buttons)
				{
					push(name, static_cast<float>(value));
				}

				for (const auto& [name, value] : state->sticks)
				{
					const auto& halves = Axes.at(name);
					push(halves.first, std::max(-static_cast<float>(value), 0.0f));
					push(halves.second, std::max(static_cast<float>(value), 0.0f));
				}

				Pad::SetInputOverride(controller, values);
			}

			void Enqueue(std::function<void()> callback) override
			{
				Host::RunOnCPUThread(std::move(callback), false);
			}

			void Pause(bool paused) override
			{
				if (paused)
				{
					VMManager::CancelFrameAdvance();
				}

				VMManager::SetPaused(paused);
			}

			void Step(unsigned frames) override
			{
				VMManager::FrameAdvance(frames);
			}

			void CancelStep() override
			{
				VMManager::CancelFrameAdvance();

				if (VMManager::GetState() == VMState::Running)
				{
					VMManager::SetPaused(true);
				}
			}

			void Event(const char* event)
			{
				if (m_pending && ((m_pendingKind == BackendKind::Stop && std::string_view(event) == "shutdown_done") ||
									 (m_pendingKind == BackendKind::Reset && std::string_view(event) == "reset_done")))
				{
					auto done = std::move(m_pending);
					m_pending = {};

					OperationResult result;
					result.status = Status();
					done(std::move(result), {});
				}
			}

			void Start(const BackendCommand& command, Done done) override
			{
				try
				{
					if (command.kind != BackendKind::Boot && !VMManager::HasValidVM())
					{
						throw Mcp::Failure("No active VM");
					}

					switch (command.kind)
					{
						case BackendKind::Boot:
							HandleBoot(command, done);
							break;
						case BackendKind::Reset:
							HandleReset(command, done);
							break;
						case BackendKind::Stop:
							HandleStop(command, done);
							break;
						case BackendKind::ChangeDisc:
							HandleChangeDisc(command, done);
							break;
						case BackendKind::EjectDisc:
							HandleEjectDisc(command, done);
							break;
						case BackendKind::SetSpeed:
							HandleSpeed(command, done);
							break;
						case BackendKind::SaveState:
							HandleSaveState(command, done);
							break;
						case BackendKind::LoadState:
							HandleLoadState(command, done);
							break;
						case BackendKind::Screenshot:
							HandleScreenshot(command, done);
							break;
						default:
							throw Mcp::Failure("Unknown emulator operation");
					}
				}
				catch (const std::exception& e)
				{
					done({}, e.what());
				}
			}
		private:
			void HandleBoot(const BackendCommand& command, Done done)
			{
				if (!m_frontend.boot)
				{
					throw Mcp::Failure("Frontend boot adapter unavailable");
				}

				const auto path = AbsolutePath(*command.path, true);

				m_frontend.boot(
					path, 
					command.flag.value_or(true), 
					[done](std::string error) { 
						done({}, std::move(error)); 
					});
			}

			void HandleStop(const BackendCommand& command, Done done)
			{
				if (!m_frontend.stop)
				{
					throw Mcp::Failure("Frontend shutdown adapter unavailable");
				}

				m_pendingKind = command.kind;
				m_pending = done;
				m_frontend.stop(command.flag.value_or(false));
			}

			void HandleReset(const BackendCommand& command, Done done)
			{
				if (Achievements::IsHardcoreModeActive() || Achievements::IsUsingRAIntegration())
				{
					throw Mcp::Failure("Reset requires manual handling in Hardcore/RAIntegration mode");
				}

				m_pendingKind = command.kind;
				m_pending = done;

				if (!VMManager::RequestReset())
				{
					m_pending = {};
					throw Mcp::Failure("Reset refused: memory card is busy");
				}
			}

			void ChangeDisc(std::string path, Done done)
			{
				if (!VMManager::ChangeDisc(path.empty() ? CDVD_SourceType::NoDisc : CDVD_SourceType::Iso, path))
				{
					throw Mcp::Failure("Disc change failed");
				}

				OperationResult result;
				result.status = Status();
				done(std::move(result), {});
			}

			void HandleChangeDisc(const BackendCommand& command, Done done)
			{
				ChangeDisc(AbsolutePath(*command.path, true), std::move(done));
			}

			void HandleEjectDisc(const BackendCommand&, Done done)
			{
				ChangeDisc({}, std::move(done));
			}

			void HandleSpeed(const BackendCommand& command, Done done)
			{
				if (command.flag.value_or(false))
				{
					VMManager::SetLimiterMode(LimiterModeType::Unlimited);
				}
				else
				{
					VMManager::SetAutomationSpeed(static_cast<float>(*command.speed));
					VMManager::SetLimiterMode(LimiterModeType::Nominal);
				}

				OperationResult result;
				result.status = Status();
				done(std::move(result), {});
			}

			std::string StatePath(const BackendCommand& command, bool load)
			{
				if (!command.slot)
				{
					return AbsolutePath(*command.path, load, command.flag.value_or(false));
				}

				const auto path = VMManager::GetSaveStateFileName(VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), *command.slot);

				if (path.empty())
				{
					throw Mcp::Failure("Cannot determine save state path");
				}

				if (!load && std::filesystem::exists(FileStatus(std::filesystem::u8path(path))) && !command.flag.value_or(false))
				{
					throw Mcp::Failure("Slot exists; set overwrite=true");
				}

				return path;
			}

			void HandleSaveState(const BackendCommand& command, Done done)
			{
				const auto path = StatePath(command, false);

				std::string failure;
				VMManager::SaveState(path.c_str(), false, false, [&](const std::string& error) { failure = error; });

				if (!failure.empty())
				{
					throw Mcp::Failure(failure);
				}

				OperationResult result;
				result.path = path;
				done(std::move(result), {});
			}

			void HandleLoadState(const BackendCommand& command, Done done)
			{
				if (Achievements::IsHardcoreModeActive())
				{
					throw Mcp::Failure("Load state is unavailable in Hardcore mode");
				}

				const auto path = StatePath(command, true);
				::Error error;

				if (!VMManager::LoadState(path.c_str(), &error))
				{
					throw Mcp::Failure(error.GetDescription());
				}

				OperationResult result;
				result.path = path;
				done(std::move(result), {});
			}

			void HandleScreenshot(const BackendCommand& command, Done done)
			{
				std::string path;
				if (command.path)
				{
					path = AbsolutePath(*command.path, false, command.flag.value_or(false));
				}

				u32 width = 0;
				u32 height = 0;
				std::vector<u32> pixels;

				if (!MTGS::SaveMemorySnapshot(1280, 720, true, true, &width, &height, &pixels))
					throw Mcp::Failure("No rendered game image is available");

				auto work = [image = RGBA8Image(width, height, std::move(pixels)), width, height, path, done]() {
					try
					{
						auto png = image.SaveToBuffer("capture.png");

						if (!png)
						{
							throw Mcp::Failure("PNG encoding failed");
						}

						if (!path.empty())
						{
							std::ofstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
							file.write(reinterpret_cast<const char*>(png->data()), static_cast<std::streamsize>(png->size()));
							file.close();
							if (!file)
							{
								throw Mcp::Failure("Cannot write screenshot file");
							}
						}

						OperationResult result;
						result.image = Base64(*png);
						result.width = width;
						result.height = height;
						result.path = path;
						done(std::move(result), {});
					}
					catch (const std::exception& e)
					{
						done({}, e.what());
					}
				};
				{
					std::lock_guard lock(m_mutex);

					if (m_closing)
					{
						throw Mcp::Failure("Server is stopping");
					}

					m_work.push_back(std::move(work));
				}
				m_ready.notify_one();
			}

			Frontend m_frontend;
			Done m_pending;
			BackendKind m_pendingKind = BackendKind::Boot;
			std::mutex m_mutex;
			std::condition_variable m_ready;
			bool m_closing = false;
			std::deque<std::function<void()>> m_work;
			std::thread m_encoder;
		};
	} // namespace

	std::shared_ptr<ControlBackend> CreateEmulatorBackend(Frontend frontend)
	{
		return std::make_shared<EmulatorBackend>(std::move(frontend));
	}

	void AttachControl(const std::shared_ptr<Control>& control, const std::shared_ptr<ControlBackend>& backend)
	{
		VMManager::SetAutomationObserver(
			[weak = std::weak_ptr(control), weakBackend = std::weak_ptr(backend)](const char* event, int controller) {
				if (auto owner = weak.lock())
				{
					try
					{
						const std::string_view name(event);

						if (name == "frame")
						{
							owner->FrameBoundary();
						}
						else if (name == "step_interrupted")
						{
							owner->InterruptStep();
						}
						else if (name != "reset_done" && name != "shutdown_done")
						{
							owner->Invalidate(event, name == "started", controller);
						}
						if (auto target = weakBackend.lock())
						{
							static_cast<EmulatorBackend&>(*target).Event(event);
						}
					}
					catch (...)
					{
						owner->CloseAdmission();
						try
						{
							owner->Stop();
						}
						catch (...)
						{
						}
					}
				}
			});
	}

	void DetachControl()
	{
		VMManager::SetAutomationObserver({});
	}
} // namespace Mcp
