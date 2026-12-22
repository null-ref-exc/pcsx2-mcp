#include "pch.h"
#include "McpControl.h"
#include <algorithm>
#include <locale>
#include <random>
#include <sstream>

namespace Mcp
{
	namespace
	{
		bool Active(const OperationInfo& info)
		{
			return info.state == "queued" || info.state == "running";
		}
	} // namespace

	struct Control::Observation
	{
		std::mutex mutex;
		std::condition_variable ready;
		OperationResult result;
		std::string error;
		std::string state;
		uint64_t frame = 0;
		bool finished = false;

		void Complete(OperationResult value, std::string failure)
		{
			std::lock_guard lock(mutex);

			if (finished)
			{
				return;
			}

			result = std::move(value);
			error = std::move(failure);
			finished = true;
			ready.notify_all();
		}
	};

	Control::Control(std::shared_ptr<ControlBackend> backend)
		: m_backend(std::move(backend))
	{
		static std::atomic<uint64_t> instances{0};

		std::random_device random;
		std::ostringstream prefix;
		prefix.imbue(std::locale::classic());
		prefix << std::hex << random() << random() << '-' << ++instances << '-';

		m_prefix = prefix.str();
	}

	void Control::RequireVM()
	{
		const auto state = m_backend->Status().state;

		if (state != "running" && state != "paused")
			throw Failure("No running or paused game is available");
	}

	std::string Control::NewOperation(const std::string& kind)
	{
		const auto id = m_prefix + std::to_string(++m_serial);

		m_operations.emplace(
			id, 
			Operation{
				.info = {
					.id = id,
					.type = kind,
					.state = "queued",
					.created_frame = m_frame,
				},
				.order = m_serial,
			});

		return id;
	}

	void Control::Finish(Operation& operation, const char* state, const std::string& reason)
	{
		operation.info.state = state;

		if (!reason.empty())
		{
			operation.info.reason = reason;
		}

		operation.ended = std::chrono::steady_clock::now();
	}

	OperationInfo Control::Describe(const Operation& operation) const
	{
		auto info = operation.info;

		if (operation.input || info.type == "step")
		{
			info.completed_frames = operation.elapsed;
			info.remaining_frames = operation.duration - operation.elapsed;
		}

		if (operation.input)
		{
			info.controller = operation.controller;
			info.scheduled_start_frame = operation.start;

			size_t index = 0;
			uint64_t offset = 0;
			while (index < operation.steps.size())
			{
				offset += operation.steps[index].frames;
				if (operation.elapsed < offset)
				{
					break;
				}

				index++;
			}

			info.step_index = index;
		}

		return info;
	}

	OperationIdsReply Control::Submit(const std::vector<InputAction>& actions)
	{
		RequireVM();

		if (const auto error = m_backend->CheckInput(); !error.empty())
		{
			throw Failure(error);
		}

		if (actions.empty() || actions.size() > 128)
		{
			throw Failure("actions must contain 1..128 entries");
		}

		const auto controllers = m_backend->Controllers();
		std::map<unsigned, size_t> counts;
		for (const auto& [id, op] : m_operations)
		{
			if (op.input && Active(op.info))
			{
				++counts[op.controller];
			}
		}

		std::vector<Operation> prepared;
		prepared.reserve(actions.size());

		for (const auto& action : actions)
		{
			Operation op;
			op.input = true;
			op.controller = action.controller ? action.controller->get() : 0;

			const auto ci = std::find_if(controllers.begin(), controllers.end(), [&](const auto& info) {
				return info.id == op.controller && info.connected;
			});

			if (ci == controllers.end())
			{
				throw Failure("Controller is not connected");
			}

			if (++counts[op.controller] > 128)
			{
				throw Failure("Controller action limit reached");
			}

			const uint64_t delay = action.delay_frames ? action.delay_frames->get() : 0;
			op.start = m_frame + (m_backend->Status().state == "paused" ? 0 : 1) + delay;

			if (action.steps)
			{
				if (action.frames || action.buttons || action.sticks)
				{
					throw Failure("steps cannot be combined with frames/buttons/sticks");
				}

				if (action.steps->empty() || action.steps->size() > 1024)
				{
					throw Failure("Expected 1..1024 steps");
				}

				for (const auto& source : *action.steps)
				{
					Step step{source.frames.get(), {}};

					if (source.buttons)
					{
						for (const auto& [name, value] : *source.buttons)
						{
							step.state.buttons.emplace(name, value.get());
						}
					}

					if (source.sticks)
					{
						for (const auto& [name, value] : *source.sticks)
						{
							step.state.sticks.emplace(name, value.get());
						}
					}

					op.steps.push_back(std::move(step));
				}
			}
			else
			{
				if (!action.frames)
				{
					throw Failure("frames is required");
				}

				Step step{action.frames->get(), {}};

				if (action.buttons)
				{
					for (const auto& [name, value] : *action.buttons)
					{
						step.state.buttons.emplace(name, value.get());
					}
				}

				if (action.sticks)
				{
					for (const auto& [name, value] : *action.sticks)
					{
						step.state.sticks.emplace(name, value.get());
					}
				}

				op.steps.push_back(std::move(step));
			}
			for (const auto& step : op.steps)
			{
				op.duration += step.frames;

				for (const auto& [name, value] : step.state.buttons)
				{
					if (!ci->buttons.contains(name))
					{
						throw Failure("Unsupported button: " + name);
					}
				}

				for (const auto& [name, value] : step.state.sticks)
				{
					if (std::find(ci->axes.begin(), ci->axes.end(), name) == ci->axes.end())
					{
						throw Failure("Unsupported axis: " + name);
					}
				}
			}

			if (op.duration + delay > 36000)
			{
				throw Failure("Action including delay exceeds 36000 frames");
			}

			prepared.push_back(std::move(op));
		}

		OperationIdsReply result;

		for (auto& op : prepared)
		{
			const auto id = NewOperation("input");
			op.info = m_operations.at(id).info;
			op.order = m_operations.at(id).order;
			m_operations[id] = std::move(op);
			result.operation_ids.push_back(id);
		}

		return result;
	}

	void Control::Prune()
	{
		const auto now = std::chrono::steady_clock::now();

		std::vector<std::pair<std::chrono::steady_clock::time_point, std::string>> ended;

		for (const auto& [id, op] : m_operations)
		{
			if (!Active(op.info))
			{
				ended.emplace_back(op.ended, id);
			}
		}

		std::sort(ended.begin(), ended.end());

		for (size_t i = 0; i < ended.size(); i++)
		{
			if (ended.size() - i > 1024 || now - ended[i].first > std::chrono::minutes(10))
			{
				m_operations.erase(ended[i].second);
			}
		}

		auto retention = [&](const Request& request) {
			auto latest = request.created;

			for (const auto& id : request.ids)
			{
				const auto it = m_operations.find(id);

				if (it == m_operations.end())
				{
					continue;
				}

				if (Active(it->second.info))
				{
					return std::chrono::steady_clock::time_point::max();
				}

				latest = std::max(latest, it->second.ended);
			}
			return latest;
		};

		std::erase_if(m_requests, [&](const auto& entry) {
			const auto until = retention(entry.second);

			return until != std::chrono::steady_clock::time_point::max() && now - until > std::chrono::minutes(10);
		});

		while (m_requests.size() > 1024)
		{
			auto oldest = std::min_element(m_requests.begin(), m_requests.end(), [&](const auto& a, const auto& b) {
				return retention(a.second) < retention(b.second);
			});

			if (oldest == m_requests.end() || retention(oldest->second) == std::chrono::steady_clock::time_point::max())
			{
				break;
			}

			m_requests.erase(oldest);
		}
	}

	void Control::Activate()
	{
		for (auto& [id, op] : m_operations)
		{
			if (op.input && op.info.state == "queued" && op.start <= m_frame)
			{
				op.info.state = "running";
				op.info.actual_start_frame = m_frame;
			}
		}
	}

	void Control::Recompose()
	{
		std::map<unsigned, InputState> states;
		std::map<std::pair<unsigned, std::string>, std::pair<uint64_t, uint64_t>> priority;

		for (const auto& [id, op] : m_operations)
		{
			if (!op.input || op.info.state != "running")
			{
				continue;
			}

			uint64_t offset = 0;
			for (const auto& step : op.steps)
			{
				if (op.elapsed >= offset + step.frames)
				{
					offset += step.frames;
					continue;
				}

				auto& state = states[op.controller];
				for (const auto& [name, value] : step.state.buttons)
				{
					state.buttons[name] = std::max(state.buttons[name], value);
				}

				for (const auto& [name, value] : step.state.sticks)
				{
					const auto rank = std::pair(op.start, op.order);
					auto& previous = priority[{op.controller, name}];

					if (rank >= previous)
					{
						previous = rank;
						state.sticks[name] = value;
					}
				}

				break;
			}
		}

		for (const auto& [controller, old] : m_applied)
		{
			if (!states.contains(controller))
			{
				m_backend->ApplyInput(controller, std::nullopt);
			}
		}

		for (const auto& [controller, state] : states)
		{
			if (!m_applied.contains(controller) || m_applied.at(controller) != state)
			{
				m_backend->ApplyInput(controller, state);
			}
		}

		m_applied = std::move(states);
	}

	void Control::FrameBoundary()
	{
		std::lock_guard lock(m_mutex);
		if (m_closed)
		{
			return;
		}

		++m_frame;
		if (const auto reason = m_backend->CheckInput(); !reason.empty())
		{
			for (auto& [id, op] : m_operations)
			{
				if (op.input && Active(op.info))
				{
					Finish(op, "cancelled", reason);
				}
			}
		}

		for (auto& [id, op] : m_operations)
		{
			if (op.input && op.info.state == "running" && ++op.elapsed == op.duration)
			{
				Finish(op, "completed");
			}
		}

		if (m_backend->Running())
		{
			Activate();
		}

		Recompose();

		if (!m_exclusive.empty())
		{
			auto& op = m_operations.at(m_exclusive);

			if (op.info.type == "step" && op.info.state == "running" && op.elapsed < op.duration)
			{
				if (++op.elapsed == op.duration)
				{
					const auto id = m_exclusive;

					m_backend->CancelStep();
					auto self = shared_from_this();
					const auto frame = m_frame;

					m_backend->Start({BackendKind::Screenshot}, [self, id, frame](OperationResult result, std::string error) {
						result.frame = frame;
						self->Complete(id, std::move(result), std::move(error));
					});
				}
			}
		}

		if (m_frame % 120 == 0)
		{
			Prune();
		}
	}

	OperationIdReply Control::Queue(const std::string& kind, std::optional<BackendCommand> command, std::optional<StepArgs> frame)
	{
		if (!m_exclusive.empty())
		{
			throw Failure("busy: another VM operation is active");
		}

		if (kind != "boot")
		{
			RequireVM();
		}
		else if (m_backend->Status().state != "shutdown")
		{
			throw Failure("A game is already active");
		}

		if (frame)
		{
			if (m_backend->Status().state != "paused")
			{
				throw Failure("step requires a paused VM");
			}

			if (const auto reason = m_backend->CheckInput(); !reason.empty())
			{
				throw Failure(reason);
			}
		}

		const auto id = NewOperation(kind);
		auto& op = m_operations.at(id);
		op.command = std::move(command);
		op.frameAdvance = std::move(frame);
		m_exclusive = id;

		auto self = shared_from_this();
		m_backend->Enqueue([self, id] { self->Begin(id); });

		return {id};
	}

	void Control::Begin(const std::string& id)
	{
		std::unique_lock lock(m_mutex);

		auto it = m_operations.find(id);
		if (m_closed || it == m_operations.end() || it->second.info.state != "queued")
		{
			return;
		}

		auto& op = it->second;
		try
		{
			if (op.frameAdvance)
			{
				if (m_backend->Status().state != "paused")
				{
					throw Failure("VM is no longer paused");
				}

				if (const auto reason = m_backend->CheckInput(); !reason.empty())
				{
					throw Failure(reason);
				}

				op.duration = op.frameAdvance->frames.get();

				Activate();
				Recompose();

				op.info.state = "running";
				m_backend->Step(static_cast<unsigned>(op.duration));

				return;
			}

			op.info.state = "running";

			auto self = shared_from_this();
			const auto command = *op.command;
			lock.unlock();

			m_backend->Start(command, [self, id](OperationResult result, std::string error) {
				self->Complete(id, std::move(result), std::move(error));
			});
		}
		catch (const std::exception& e)
		{
			Complete(id, {}, e.what());
		}
	}

	void Control::Complete(const std::string& id, OperationResult result, std::string error)
	{
		std::lock_guard lock(m_mutex);

		auto it = m_operations.find(id);
		if (it == m_operations.end() || !Active(it->second.info))
		{
			return;
		}

		auto& op = it->second;
		op.info.result = std::move(result);

		Finish(op, error.empty() ? "completed" : "failed", error);

		if (id == m_exclusive)
		{
			m_exclusive.clear();
		}
	}

	OperationInfo Control::Cancel(const std::string& id)
	{
		auto it = m_operations.find(id);

		if (it == m_operations.end())
		{
			throw Failure("Unknown or expired operation ID");
		}

		auto& op = it->second;
		if (Active(op.info))
		{
			if (!op.input && op.info.state == "running" && (op.info.type != "step" || op.elapsed == op.duration))
			{
				throw Failure("Operation has started and cannot be cancelled");
			}

			if (op.info.type == "step")
			{
				m_backend->CancelStep();
			}

			Finish(op, "cancelled", "Cancelled by client");

			if (m_exclusive == id)
			{
				m_exclusive.clear();
			}

			Recompose();
		}

		return Describe(op);
	}

	void Control::Invalidate(const std::string& reason, bool newSession, int controller)
	{
		std::lock_guard lock(m_mutex);

		for (auto& [id, op] : m_operations)
		{
			if (op.input && Active(op.info) && (controller < 0 || op.controller == static_cast<unsigned>(controller)))
			{
				Finish(op, "cancelled", reason);
			}
		}

		if (!m_exclusive.empty())
		{
			const auto& op = m_operations.at(m_exclusive);

			if (op.info.type == "step" && (op.info.state == "queued" || op.elapsed < op.duration))
			{
				Cancel(m_exclusive);
			}
		}

		Recompose();

		if (newSession)
		{
			m_frame = 0;
		}
	}

	void Control::InterruptStep()
	{
		std::lock_guard lock(m_mutex);

		if (!m_exclusive.empty())
		{
			const auto& op = m_operations.at(m_exclusive);

			if (op.info.type == "step" && op.elapsed < op.duration)
			{
				Cancel(m_exclusive);
			}
		}
	}

	void Control::CloseAdmission()
	{
		std::vector<std::shared_ptr<Observation>> pending;
		
		{
			std::lock_guard lock(m_mutex);
			m_closed = true;

			for (const auto& weak : m_observations)
			{
				if (auto observation = weak.lock())
				{
					pending.push_back(std::move(observation));
				}
			}

			m_observations.clear();
		}

		for (const auto& observation : pending)
		{
			observation->Complete({}, "Server is stopping");
		}
	}

	void Control::Stop()
	{
		CloseAdmission();

		std::lock_guard lock(m_mutex);

		if (!m_exclusive.empty() && m_operations.at(m_exclusive).info.type == "step")
		{
			m_backend->CancelStep();
		}

		for (auto& [id, op] : m_operations)
		{
			if (Active(op.info))
			{
				Finish(op, "cancelled", "Server stopped; started side effects are not rolled back");
			}
		}

		m_exclusive.clear();

		Recompose();
	}

	StatusReply Control::GetStatus()
	{
		std::lock_guard lock(m_mutex);

		auto vm = m_backend->Status();
		StatusReply result{vm.state, vm.game, vm.speed, vm.unlimited, m_frame, m_backend->Controllers(), {}};

		for (const auto& [id, op] : m_operations)
		{
			if (Active(op.info))
			{
				result.active_operations.push_back(Describe(op));
			}
		}

		return result;
	}

	ToolReply<ObserveReply> Control::Observe()
	{
		auto observation = std::make_shared<Observation>();

		{
			std::lock_guard lock(m_mutex);

			if (m_closed)
			{
				throw Failure("Server is stopping");
			}

			RequireVM();

			if (!m_exclusive.empty())
			{
				throw Failure("busy: a VM operation is active");
			}

			std::erase_if(m_observations, [](const auto& weak) { return weak.expired(); });
			m_observations.push_back(observation);
		}

		try
		{
			auto self = shared_from_this();

			m_backend->Enqueue([self, observation] {
				{
					std::lock_guard lock(self->m_mutex);

					if (self->m_closed || !self->m_exclusive.empty())
					{
						observation->Complete({}, self->m_closed ? "Server is stopping" : "busy: a VM operation is active");
						return;
					}

					const auto vm = self->m_backend->Status();

					if (vm.state != "running" && vm.state != "paused")
					{
						observation->Complete({}, "No running or paused game is available");
						return;
					}

					observation->state = vm.state;
					observation->frame = self->m_frame;
				}

				self->m_backend->Start({BackendKind::Screenshot}, [observation](OperationResult result, std::string error) {
					observation->Complete(std::move(result), std::move(error));
				});
			});
		}
		catch (const std::exception& e)
		{
			observation->Complete({}, e.what());
		}

		std::unique_lock lock(observation->mutex);
		if (!observation->ready.wait_for(lock, std::chrono::seconds(15), [&] { return observation->finished; }))
		{
			observation->finished = true;
			throw Failure("Image capture timed out");
		}

		if (!observation->error.empty())
		{
			throw Failure(observation->error);
		}

		if (!observation->result.image || !observation->result.width || !observation->result.height)
		{
			throw Failure("Image capture returned no PNG");
		}

		return {{observation->state, observation->frame, *observation->result.width, *observation->result.height},
			std::move(observation->result.image)};
	}

	ToolReply<OperationInfo> Control::GetOperation(const IdArgs& args)
	{
		std::lock_guard lock(m_mutex);

		const auto it = m_operations.find(args.id);
		if (it == m_operations.end())
		{
			throw Failure("Unknown or expired operation ID");
		}

		auto info = Describe(it->second);
		std::optional<std::string> image;

		if (info.result && info.result->image)
		{
			image = std::move(info.result->image);
			info.result->image.reset();
		}

		return {std::move(info), std::move(image)};
	}

	OperationInfo Control::CancelOperation(const IdArgs& args)
	{
		std::lock_guard lock(m_mutex);

		if (m_closed)
		{
			throw Failure("Server is stopping");
		}

		return Cancel(args.id);
	}

	CancelledReply Control::CancelAllInputs(const ControllerArgs& args)
	{
		std::lock_guard lock(m_mutex);
		if (m_closed)
		{
			throw Failure("Server is stopping");
		}

		unsigned count = 0;
		for (auto& [id, op] : m_operations)
		{
			if (op.input && Active(op.info) && (!args.controller || op.controller == args.controller->get()))
			{
				Finish(op, "cancelled", "Cancelled by client");
				++count;
			}
		}

		Recompose();
		return {count};
	}

	StateReply Control::Pause()
	{
		std::lock_guard lock(m_mutex);
		RequireVM();

		if (!m_exclusive.empty())
		{
			if (m_operations.at(m_exclusive).info.type == "step")
			{
				Cancel(m_exclusive);
			}
			else
			{
				throw Failure("busy: a VM operation is active");
			}
		}

		m_backend->Pause(true);
		return {"paused"};
	}

	StateReply Control::Resume()
	{
		std::lock_guard lock(m_mutex);
		RequireVM();

		if (!m_exclusive.empty())
		{
			throw Failure("busy: a VM operation is active");
		}

		if (m_backend->Status().state == "paused")
		{
			Activate();
			Recompose();
		}

		m_backend->Pause(false);
		return {"running"};
	}

	std::vector<std::string> Control::CallIds(const char* name, const std::optional<std::string>& key,
		std::string fingerprint, const std::function<std::vector<std::string>()>& action)
	{
		std::lock_guard lock(m_mutex);
		if (m_closed)
		{
			throw Failure("Server is stopping");
		}

		Prune();
		fingerprint.insert(0, name);

		if (key && !key->empty())
		{
			if (const auto it = m_requests.find(*key); it != m_requests.end())
			{
				if (it->second.fingerprint != fingerprint)
				{
					throw Failure("request_id already used for different arguments");
				}

				return it->second.ids;
			}
		}

		auto ids = action();
		if (key && !key->empty())
		{
			m_requests.emplace(*key, Request{std::move(fingerprint), ids, std::chrono::steady_clock::now()});
		}

		return ids;
	}

	OperationIdReply Control::CallOne(const char* name, const std::optional<std::string>& key,
		std::string fingerprint, const std::function<OperationIdReply()>& action)
	{
		return {
			CallIds(name, key, std::move(fingerprint), [&] {
				return std::vector<std::string>{action().operation_id};
			}).front()
		};
	}

	OperationIdsReply Control::CallMany(const char* name, const std::optional<std::string>& key,
		std::string fingerprint, const std::function<OperationIdsReply()>& action)
	{
		return {
			CallIds(name, key, std::move(fingerprint), [&] { return action().operation_ids; })
		};
	}

	OperationIdReply Control::StepFrames(const StepArgs& args)
	{
		return CallOne(
			"step", 
			args.request_id, 
			rfl::json::write(args), 
			[&] { return Queue("step", {}, args); }
		);
	}

	OperationIdsReply Control::SendInput(const SendInputArgs& args)
	{
		return CallMany(
			"send_input", 
			args.request_id, 
			rfl::json::write(args), 
			[&] { return Submit(args.actions); }
		);
	}

	OperationIdReply Control::Boot(const BootArgs& args)
	{
		return CallOne(
			"boot", 
			args.request_id,
			rfl::json::write(args), 
			[&] { return Queue("boot", BackendCommand{BackendKind::Boot, args.path, args.fast_boot.value_or(true)}); }
		);
	}

	OperationIdReply Control::Reset(const RequestArgs& args)
	{
		return CallOne(
			"reset", 
			args.request_id, 
			rfl::json::write(args), 
			[&] { return Queue("reset", BackendCommand{BackendKind::Reset}); }
		);
	}

	OperationIdReply Control::StopVm(const StopArgs& args)
	{
		return CallOne(
			"stop", 
			args.request_id, 
			rfl::json::write(args), 
			[&] { return Queue("stop", BackendCommand{BackendKind::Stop, {}, args.save_resume_state.value_or(false)}); }
		);
	}

	OperationIdReply Control::ChangeDisc(const DiscArgs& args)
	{
		return CallOne(
			"change_disc", 
			args.request_id, 
			rfl::json::write(args), 
			[&] { return Queue("change_disc", BackendCommand{BackendKind::ChangeDisc, args.path}); }
		);
	}

	OperationIdReply Control::EjectDisc(const RequestArgs& args)
	{
		return CallOne(
			"eject_disc", 
			args.request_id,
			rfl::json::write(args), 
			[&] { return Queue("eject_disc", BackendCommand{BackendKind::EjectDisc}); }
		);
	}

	OperationIdReply Control::SetSpeed(const SpeedArgs& args)
	{
		return CallOne(
			"set_speed", 
			args.request_id, 
			rfl::json::write(args), 
			[&] {
				if (args.unlimited.value_or(false) == args.multiplier.has_value())
				{
					throw Failure("Set either multiplier or unlimited=true");
				}

				BackendCommand command{BackendKind::SetSpeed};
				command.flag = args.unlimited.value_or(false);

				if (args.multiplier)
				{
					command.speed = args.multiplier->get();
				}

			return Queue("set_speed", command);
			}
		);
	}

	SaveStatesReply Control::ListSaveStates()
	{
		std::lock_guard lock(m_mutex);

		if (m_closed)
		{
			throw Failure("Server is stopping");
		}

		RequireVM();

		return {m_backend->SaveStates()};
	}

	OperationIdReply Control::SaveState(const SaveArgs& args)
	{
		return CallOne(
			"save_state", 
			args.request_id,
			rfl::json::write(args), 
			[&] {
				if (args.slot.has_value() == args.path.has_value())
				{
					throw Failure("Set either slot or path");
				}

				BackendCommand command{BackendKind::SaveState, args.path, args.overwrite.value_or(false)};
				if (args.slot)
				{
					command.slot = args.slot->get();
				}

				return Queue("save_state", command);
			}
		);
	}

	OperationIdReply Control::LoadState(const LoadArgs& args)
	{
		return CallOne(
			"load_state",
			args.request_id, 
			rfl::json::write(args), 
			[&] {
				if (args.slot.has_value() == args.path.has_value())
				{
					throw Failure("Set either slot or path");
				}

				BackendCommand command{BackendKind::LoadState, args.path};
				if (args.slot)
				{
					command.slot = args.slot->get();
				}

				return Queue("load_state", command);
			}
		);
	}
} // namespace Mcp
