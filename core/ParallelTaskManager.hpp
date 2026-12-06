#pragma once

#include <atomic>
#include <concepts>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#include "Event.hpp"

namespace vkbase
{

    extern thread_local std::stop_token stop_token;

    namespace detail
    {
        template<typename T>
        struct is_optional : std::false_type {};

        template<typename U>
        struct is_optional<std::optional<U>> : std::true_type {};

        template<typename T>
        inline constexpr bool is_optional_v = is_optional<std::remove_cvref_t<T>>::value;

        template<typename T>
        struct is_std_function_like : std::false_type {};

        template<typename Sig>
        struct is_std_function_like<std::function<Sig>> : std::true_type {};

        template<typename Sig>
        struct is_std_function_like<std::move_only_function<Sig>> : std::true_type {};

        template<typename T>
        inline constexpr bool is_std_function_like_v = is_std_function_like<std::remove_cvref_t<T>>::value;

        template<typename T>
        inline constexpr bool is_nullable_callable_v =
            is_std_function_like_v<T> ||
            (std::is_pointer_v<std::remove_cvref_t<T>> &&
             std::is_function_v<std::remove_pointer_t<std::remove_cvref_t<T>>>);

        template<typename T>
        inline constexpr bool is_direct_finisher_v =
            std::is_invocable_v<T> || std::is_invocable_v<T&>;

        template<typename T>
        struct is_optional_finisher : std::false_type {};

        template<typename U>
        struct is_optional_finisher<std::optional<U>> : std::bool_constant<is_direct_finisher_v<U>> {};

        template<typename T>
        inline constexpr bool is_optional_finisher_v = is_optional_finisher<std::remove_cvref_t<T>>::value;

        template<typename F>
        inline constexpr bool is_valid_finisher_return_v =
            is_direct_finisher_v<std::decay_t<F>> || is_optional_finisher_v<F>;

        template<typename F>
        void invokeFinisher(F&& f)
        {
            using D = std::remove_cvref_t<F>;
            if constexpr (is_optional_v<D>)
            {
                if (f.has_value())
                    invokeFinisher(std::move(*f));
            }
            else if constexpr (is_nullable_callable_v<D>)
            {
                if (f)
                {
                    if constexpr (std::is_invocable_v<D>)
                        std::move(f)();
                    else
                        f();
                }
            }
            else
            {
                if constexpr (std::is_invocable_v<D>)
                    std::move(f)();
                else
                    f();
            }
        }

        template<typename Ret, typename TaskFunc>
        std::move_only_function<Ret(std::stop_token)> wrapTask(TaskFunc&& task)
        {
            using DecayedTask = std::decay_t<TaskFunc>;
            if constexpr (std::is_invocable_v<TaskFunc&&, std::stop_token> &&
                          std::is_constructible_v<std::move_only_function<Ret(std::stop_token)>, TaskFunc&&>)
            {
                return std::move_only_function<Ret(std::stop_token)>(std::forward<TaskFunc>(task));
            }
            else if constexpr (std::is_invocable_v<DecayedTask&, std::stop_token>)
            {
                return [t = std::forward<TaskFunc>(task)](std::stop_token st) mutable -> Ret
                {
                    return t(st);
                };
            }
            else if constexpr (std::is_invocable_v<DecayedTask, std::stop_token>)
            {
                return [t = std::forward<TaskFunc>(task)](std::stop_token st) mutable -> Ret
                {
                    return std::move(t)(st);
                };
            }
            else if constexpr (std::is_invocable_v<DecayedTask&>)
            {
                return [t = std::forward<TaskFunc>(task)](std::stop_token) mutable -> Ret
                {
                    return t();
                };
            }
            else
            {
                return [t = std::forward<TaskFunc>(task)](std::stop_token) mutable -> Ret
                {
                    return std::move(t)();
                };
            }
        }
    }

    template<typename F>
    concept TaskCallable =
        std::is_invocable_v<F, std::stop_token> || std::is_invocable_v<F>;

    template<TaskCallable F>
    using task_result_t =
        typename decltype([]{
            if constexpr (std::is_invocable_v<F, std::stop_token>)
                return std::type_identity<std::invoke_result_t<F, std::stop_token>>{};
            else
                return std::type_identity<std::invoke_result_t<F>>{};
        }())::type;

    template<typename F>
    concept SingleTaskFunc =
        TaskCallable<F> &&
        (std::is_void_v<task_result_t<F>> || detail::is_valid_finisher_return_v<task_result_t<F>>);


    struct IRunningTask
    {
        virtual void callFinisher()=0;
        virtual void callDetachAction()=0;
        virtual ~IRunningTask()=default;

        std::jthread thread;
        std::atomic<bool> finished{false};
    };

    template<typename T>
    struct RunningTask:IRunningTask
    {
        std::move_only_function<void(T)> finisher;
        std::move_only_function<void(T)> detachAction;
        std::optional<T> data;

        void callFinisher() override
        {
            if (data.has_value())
            {
                if (finisher)
                    finisher(std::move(*data));
                data.reset();
            }
        }

        void callDetachAction() override
        {
            if (data.has_value())
            {
                if (detachAction)
                    detachAction(std::move(*data));
                data.reset();
            }
        }

        RunningTask()
        {
            std::cout<<"RunningTask created\n";
        }

        //delete copy and move constructors and assignment operators
        RunningTask(const RunningTask&) = delete;
        RunningTask& operator=(const RunningTask&) = delete;
        RunningTask(RunningTask&&) = delete;
        RunningTask& operator=(RunningTask&&) = delete;

        ~RunningTask() override
        {
            if (thread.joinable())
                thread.join();
            std::cout<<"RunningTask destroyed\n";
        }
    };

    template<>
    struct RunningTask<void>:IRunningTask
    {
        std::move_only_function<void()> finisher;
        std::move_only_function<void()> detachAction;

        void callFinisher() override
        {
            if (finisher)
                finisher();
        }

        void callDetachAction() override
        {
            if (detachAction)
                detachAction();
        }

        RunningTask()
        {
            std::cout<<"RunningTask created\n";
        }

        RunningTask(const RunningTask&) = delete;
        RunningTask& operator=(const RunningTask&) = delete;
        RunningTask(RunningTask&&) = delete;
        RunningTask& operator=(RunningTask&&) = delete;

        ~RunningTask() override
        {
            if (thread.joinable())
                thread.join();
            std::cout<<"RunningTask destroyed\n";
        }
    };

    template<typename F>
    struct RunningFinisherTask:IRunningTask
    {
        std::optional<F> finisher;

        void callFinisher() override
        {
            if (finisher.has_value())
            {
                detail::invokeFinisher(std::move(*finisher));
                finisher.reset();
            }
        }

        void callDetachAction() override
        {
            finisher.reset();
        }

        RunningFinisherTask()
        {
            std::cout<<"RunningTask created\n";
        }

        RunningFinisherTask(const RunningFinisherTask&) = delete;
        RunningFinisherTask& operator=(const RunningFinisherTask&) = delete;
        RunningFinisherTask(RunningFinisherTask&&) = delete;
        RunningFinisherTask& operator=(RunningFinisherTask&&) = delete;

        ~RunningFinisherTask() override
        {
            if (thread.joinable())
                thread.join();
            std::cout<<"RunningTask destroyed\n";
        }
    };

    struct RunningVoidTask:IRunningTask
    {
        void callFinisher() override {}
        void callDetachAction() override {}

        RunningVoidTask()
        {
            std::cout<<"RunningTask created\n";
        }

        RunningVoidTask(const RunningVoidTask&) = delete;
        RunningVoidTask& operator=(const RunningVoidTask&) = delete;
        RunningVoidTask(RunningVoidTask&&) = delete;
        RunningVoidTask& operator=(RunningVoidTask&&) = delete;

        ~RunningVoidTask() override
        {
            if (thread.joinable())
                thread.join();
            std::cout<<"RunningTask destroyed\n";
        }
    };

    struct IQueuedTask
    {
        virtual std::unique_ptr<IRunningTask> run(std::atomic<int>& runningThreads)=0;
        virtual ~IQueuedTask()=default;
    };

    template<typename T>
    struct QueuedTask:IQueuedTask
    {
        std::move_only_function<T(std::stop_token stop_token)> task;
        std::move_only_function<void(T)> taskFinisher;
        std::move_only_function<void(T)> detachAction;

        std::unique_ptr<IRunningTask> run(std::atomic<int>& runningThreads) override
        {
            ++runningThreads;
            auto running_task=std::make_unique<RunningTask<T>>();
            running_task->finisher=std::move(taskFinisher);
            running_task->detachAction=std::move(detachAction);
            running_task->thread = std::jthread(
                [task_ptr=running_task.get(),fn=std::move(task)](std::stop_token stop_token) mutable
            {
                vkbase::stop_token=stop_token;
                task_ptr->data.emplace(fn(stop_token));
                task_ptr->finished=true;
            });

            return running_task;
        }
    };

    template<>
    struct QueuedTask<void>:IQueuedTask
    {
        std::move_only_function<void(std::stop_token stop_token)> task;
        std::move_only_function<void()> taskFinisher;
        std::move_only_function<void()> detachAction;

        std::unique_ptr<IRunningTask> run(std::atomic<int>& runningThreads) override
        {
            ++runningThreads;
            auto running_task=std::make_unique<RunningTask<void>>();
            running_task->finisher=std::move(taskFinisher);
            running_task->detachAction=std::move(detachAction);
            running_task->thread = std::jthread(
                [task_ptr=running_task.get(),fn=std::move(task)](std::stop_token stop_token) mutable
            {
                vkbase::stop_token=stop_token;
                fn(stop_token);
                task_ptr->finished=true;
            });

            return running_task;
        }
    };

    template<typename F>
    struct QueuedFinisherTask:IQueuedTask
    {
        std::move_only_function<F(std::stop_token stop_token)> task;

        std::unique_ptr<IRunningTask> run(std::atomic<int>& runningThreads) override
        {
            ++runningThreads;
            auto running_task=std::make_unique<RunningFinisherTask<F>>();
            running_task->thread = std::jthread(
                [task_ptr=running_task.get(),fn=std::move(task)](std::stop_token stop_token) mutable
            {
                vkbase::stop_token=stop_token;
                task_ptr->finisher.emplace(fn(stop_token));
                task_ptr->finished=true;
            });

            return running_task;
        }
    };

    struct QueuedVoidTask:IQueuedTask
    {
        std::move_only_function<void(std::stop_token stop_token)> task;

        std::unique_ptr<IRunningTask> run(std::atomic<int>& runningThreads) override
        {
            ++runningThreads;
            auto running_task=std::make_unique<RunningVoidTask>();
            running_task->thread = std::jthread(
                [task_ptr=running_task.get(),fn=std::move(task)](std::stop_token stop_token) mutable
            {
                vkbase::stop_token=stop_token;
                fn(stop_token);
                task_ptr->finished=true;
            });

            return running_task;
        }
    };


    class ParallelTaskManager
    {
    protected:
        int maxThreads=1;
        int acceptThreads=1;
        std::atomic<int> runningThreads=0;
        std::deque<std::unique_ptr<IRunningTask>> running_tasks;
        std::deque<std::unique_ptr<IQueuedTask>> queued_tasks;
        std::vector<std::unique_ptr<IRunningTask>> detached_tasks;
        int queueSize=1;

        void enqueueTask(std::unique_ptr<IQueuedTask> new_task)
        {
            if(runningThreads < maxThreads) // free thread available
            {
                if(running_tasks.size() == acceptThreads)
                {
                    running_tasks.back()->thread.request_stop();
                    detached_tasks.push_back(std::move(running_tasks.back()));
                    running_tasks.pop_back();
                }

                running_tasks.emplace_front(new_task->run(runningThreads));
            }
            else if (queueSize > 0)
            {
                if (queued_tasks.size() == queueSize)
                {
                    queued_tasks.pop_front();
                }
                queued_tasks.emplace_back(std::move(new_task));
            }
        }

    public:

        explicit ParallelTaskManager(int maxThreads=1, int acceptThreads=1, int queue_size=1):
        maxThreads(maxThreads),acceptThreads(acceptThreads),queueSize(queue_size)
        {
            if(acceptThreads>maxThreads)
                throw std::runtime_error("acceptThreads>maxThreads");
        }

        explicit ParallelTaskManager(int maxThreads=1, int queue_size=1, bool only_finish_last=false):
        maxThreads(maxThreads),queueSize(queue_size)
        {
            if (only_finish_last)
                acceptThreads=1;
            else
                acceptThreads=maxThreads;
        }

        //get result type of task function, for all cases: with stop_token or without it
        template <TaskCallable F>
        using task_result_t = vkbase::task_result_t<F>;

        template<SingleTaskFunc TaskFunc>
        void runTask(TaskFunc&& task)
        {
            using RawR = vkbase::task_result_t<TaskFunc>;
            if constexpr (std::is_void_v<RawR>)
            {
                auto new_task = std::make_unique<QueuedVoidTask>();
                new_task->task = detail::wrapTask<void>(std::forward<TaskFunc>(task));
                enqueueTask(std::move(new_task));
            }
            else
            {
                using F = std::decay_t<RawR>;
                auto new_task = std::make_unique<QueuedFinisherTask<F>>();
                new_task->task = detail::wrapTask<F>(std::forward<TaskFunc>(task));
                enqueueTask(std::move(new_task));
            }
        }

        template<TaskCallable TaskFunc, typename FinisherFunc>
        void runTask(TaskFunc&& task, FinisherFunc&& taskFinisher)
        {
            using RawT = vkbase::task_result_t<TaskFunc>;
            if constexpr (std::is_void_v<RawT>)
                runTask(std::forward<TaskFunc>(task), std::forward<FinisherFunc>(taskFinisher), [](){});
            else
                runTask(std::forward<TaskFunc>(task), std::forward<FinisherFunc>(taskFinisher), [](std::decay_t<RawT>){});
        }

        template<TaskCallable TaskFunc, typename FinisherFunc, typename DetachAction>
        void runTask(TaskFunc&& task, FinisherFunc&& taskFinisher, DetachAction&& detachAction)
        {
            using RawT = vkbase::task_result_t<TaskFunc>;
            if constexpr (std::is_void_v<RawT>)
            {
                auto new_task = std::make_unique<QueuedTask<void>>();
                new_task->task = detail::wrapTask<void>(std::forward<TaskFunc>(task));
                new_task->taskFinisher = std::forward<FinisherFunc>(taskFinisher);
                new_task->detachAction = std::forward<DetachAction>(detachAction);
                enqueueTask(std::move(new_task));
            }
            else
            {
                using T = std::decay_t<RawT>;
                auto new_task = std::make_unique<QueuedTask<T>>();
                new_task->task = detail::wrapTask<T>(std::forward<TaskFunc>(task));
                new_task->taskFinisher = std::forward<FinisherFunc>(taskFinisher);
                new_task->detachAction = std::forward<DetachAction>(detachAction);
                enqueueTask(std::move(new_task));
            }
        }

        void finish();
        void terminateAll();
        void detachAll();
        int get_threads_running();

        virtual ~ParallelTaskManager()
        {
            terminateAll();
        }

        bool idle() const
        {
            return running_tasks.empty()&&detached_tasks.empty();
        }

        bool isFree() const
        {
            return running_tasks.empty();
        }
    };


    class AutoParallelTaskManager:public ParallelTaskManager,public vkbase::OnSyncReceiver
    {
    public:
        explicit AutoParallelTaskManager(int maxThreads=1,int queue_size=1, bool only_finish_last=false ,int priority=0):
        ParallelTaskManager(maxThreads,queue_size,only_finish_last)
        {
            vkbase::OnSyncReceiver::disable();
            vkbase::OnSyncReceiver::setPriority(priority);
        }

        template<SingleTaskFunc TaskFunc>
        void runTask(TaskFunc&& task)
        {
            ParallelTaskManager::runTask(std::forward<TaskFunc>(task));
            if(!this->running_tasks.empty())
                vkbase::OnSyncReceiver::enable();
        }

        template<TaskCallable TaskFunc, typename FinisherFunc>
        void runTask(TaskFunc&& task, FinisherFunc&& taskFinisher)
        {
            ParallelTaskManager::runTask(std::forward<TaskFunc>(task), std::forward<FinisherFunc>(taskFinisher));
            if(!this->running_tasks.empty())
                vkbase::OnSyncReceiver::enable();
        }

        template<TaskCallable TaskFunc, typename FinisherFunc, typename DetachAction>
        void runTask(TaskFunc&& task, FinisherFunc&& taskFinisher, DetachAction&& detachAction)
        {
            ParallelTaskManager::runTask(std::forward<TaskFunc>(task), std::forward<FinisherFunc>(taskFinisher), std::forward<DetachAction>(detachAction));
            if(!this->running_tasks.empty())
                vkbase::OnSyncReceiver::enable();
        }

    protected:
        void onUpdateLogic(uint32_t imageIndex) override
        {
            this->finish();
            if(this->running_tasks.empty())
                vkbase::OnSyncReceiver::disable();
        }
    };
}
