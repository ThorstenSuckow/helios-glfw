/**
 * @file GLFWPlatformManager.ixx
 * @brief GLFW-backed platform manager handling runtime init, window lifecycle, and frame service commands.
 */
module;

#include <glad/gl.h>
#include <GLFW/glfw3.h>
#include <cassert>
#include <ostream>
#include <ranges>
#include <vector>

#include "helios-glfw-config.h"

export module helios.glfw.GLFWPlatformManager;

import helios.core.log;

import helios.ecs;
import helios.ecs.entity.QueryAccessSet;
import helios.ecs.entity.query.Query;
import helios.ecs.entity.concepts;

import helios.engine.core;
import helios.engine.spatial;
import helios.engine.rendering;
import helios.engine.runtime;
import helios.engine.runtime.gameloop.types;
import helios.engine.state;
import helios.engine.platform;

import helios.glfw.components;
import helios.glfw.types;

using namespace helios::engine::spatial::components;

using namespace helios::engine::platform::environment::commands;
using namespace helios::engine::platform::lifecycle::commands;
using namespace helios::engine::platform::environment::components;
using namespace helios::engine::platform::window::commands;
using namespace helios::engine::platform::window::types;
using namespace helios::engine::platform::window::components;
using namespace helios::glfw::components;
using namespace helios::glfw::types;
using namespace helios::engine::state::commands;
using namespace helios::engine::state::types;
using namespace helios::ecs::common::concepts;
using namespace helios::engine::core::types;
using namespace helios::ecs;
using namespace helios::engine::runtime::enginestate::types;

#define HELIOS_LOG_SCOPE "helios::glfw::GLFWPlatformManager"
export namespace helios::glfw {

    /**
     * @brief Concrete manager integrating GLFW with helios runtime/window command flow.
     *
     *
     * @tparam THandle Window/entity handle type.
     */
    template<typename THandle, typename TRenderHandles>
    class GLFWPlatformManager {

        using EntityWorld = entity::EntityWorld;
        using RenderTargetHandle = typename TRenderHandles::RenderTargetHandle;
        using UpdateContext = helios::engine::runtime::gameloop::types::UpdateContext;
        using RenderTargetSize = engine::rendering::common::types::RenderTargetSize;
        using RenderTargetBindingComponent = engine::rendering::common::components::RenderTargetBindingComponent<TRenderHandles>;

        template<typename TMemberHandle, typename TRead, typename TWrite, typename TFilter = ecs::entity::query::Filter<ecs::entity::query::AnyDirty<>>>
        using Query = ecs::entity::query::Query<TMemberHandle, TRead, TWrite, TFilter>;

        template<typename ... TReads>
        using Read = ecs::entity::ReadSet<TReads...>;

        template<typename ... TWrites>
        using Write = ecs::entity::WriteSet<TWrites...>;

        using CurrentContextQuery = Query<
            THandle,
            Read<CurrentContextComponent>, Write<>
        >;


    public:
        using CommandBuffer = ecs::command::TypedCommandBuffer<
            WindowResizeCommand<THandle>,
            StateCommand<EngineState>
        >;
    private:

        using Session = helios::engine::runtime::Session;
        using RuntimeEnvironment = helios::engine::runtime::RuntimeEnvironment;

        using RenderBackend = helios::engine::rendering::RenderBackend;

        std::vector<WindowResizeCommand<THandle>> pendingResizeCommands_;

        std::vector<WindowCreateCommand<THandle>> windowCreateCommands_;

        std::vector<SwapBuffersCommand<THandle>> pendingBufferSwaps_;

        std::vector<WindowCloseCommand<THandle>> pendingCloseCommands_;

        std::vector<THandle> currentContexts_;

        bool shouldInit_ = false;

        bool shouldShutdown_ = false;

        bool pollEvents_ = false;

        bool initialized_ = false;

        inline static const helios::core::log::Logger& logger_ = helios::core::log::LogManager::loggerForScope(
                   HELIOS_LOG_SCOPE);


        /**
         * @brief Initializes GLFW and transitions runtime/session from booting to boot request.
         *
         * @param updateContext Frame-local update context.
         */
        bool initPlatform(UpdateContext&, RuntimeEnvironment& runtimeEnvironment, Session& session, RenderBackend& renderBackend) noexcept {

            if (!shouldInit_ || initialized_) {
                return false;
            }

            if (glfwInit() == GLFW_FALSE) {
                assert(false && "Failed to initialize glfw");
            }

            renderBackend.configureWindowCreationHints();

            assert(session.state<EngineState>() == EngineState::Booting &&
                "Expected EngineState to be Booting during platform initialization");

            /**
             * @todo should be commands, session should not be mutable from shared UpdateContext
             */
            initialized_ = session.initialize() && runtimeEnvironment.initialize();
            
            shouldInit_ = false;
            
            return initialized_;
        }


        /**
         * @brief Creates a native GLFW window and binds it to the requested window entity.
         *
         * @param updateContext Frame-local update context.
         * @param cmd Window creation command containing target handle and config.
         *
         * @return `true` if the window was created and bound successfully; otherwise `false`.
         */
        bool createWindow(
            UpdateContext&,
            CurrentContextQuery& currentContextQuery,
            entity::EntityManager<THandle>& entityManager,
            const WindowCreateCommand<THandle>& cmd,
            CommandBuffer& commandBuffer
        ) noexcept {

            auto window = entityManager.entity(cmd.windowHandle);

            using TCommandBuffer = std::remove_cvref_t<CommandBuffer>;

            if (!window) {
                return false;
            }

            auto& cfg = cmd.windowConfig;

            auto* nativeHandle = glfwCreateWindow(
                static_cast<int>(cfg.size[0]),
                static_cast<int>(cfg.size[1]),
                cfg.title.c_str(),
                nullptr,
                nullptr
            );

            assert(nativeHandle && "Failed to create GLFW window");

            if (cfg.aspectRatioNumer > 0 && cfg.aspectRatioDenom > 0) {
                glfwSetWindowAspectRatio(
                    nativeHandle,
                    static_cast<int>(cfg.aspectRatioNumer),
                    static_cast<int>(cfg.aspectRatioDenom)
                );
            }

            assert(window->template has<WindowCreateRequestComponent>() && "Expected entity to have WindowCreateRequestComponent");
            window->template remove<WindowCreateRequestComponent>();
            assert(!window->template has<WindowCreateRequestComponent>() && "Expected entity to not have WindowCreateRequestComponent");
            assert(!window->template has<WindowComponent>() && "Expected entity to not have WindowComponent");
            window->template add<WindowComponent>(
                std::move(cfg.title),
                cfg.aspectRatioNumer,
                cfg.aspectRatioDenom
            );
            window->template add<Size2DComponent>(WindowSize(static_cast<float>(cfg.size[0]), static_cast<float>(cfg.size[1])));
            window->template add<GLFWWindowHandleComponent>(nativeHandle);

            removeCurrentContext(currentContextQuery, entityManager);

            glfwMakeContextCurrent(nativeHandle);
            glfwSwapInterval(cfg.vsyncEnabled ? 1 : 0);
            window->template add<CurrentContextComponent>();

            window->template add<WindowShownComponent>();
            window->template add<GLFWWindowUserPointerComponent<THandle, TCommandBuffer>>(
                GLFWWindowUserPointer<THandle, TCommandBuffer>(
                    cmd.windowHandle, &commandBuffer
            ));

            installResizeListener(cmd.windowHandle, entityManager);


            int renderTargetWidth = 0;
            int renderTargetHeight = 0;
            int windowWidth = 0;
            int windowHeight = 0;

            glfwGetFramebufferSize(nativeHandle, &renderTargetWidth, &renderTargetHeight);
            glfwGetWindowSize(nativeHandle, &windowWidth, &windowHeight);

            commandBuffer.template add<WindowResizeCommand<THandle>>(
                cmd.windowHandle,
                WindowSize(static_cast<float>(windowWidth), static_cast<float>(windowHeight)),
                RenderTargetSize(static_cast<float>(renderTargetWidth), static_cast<float>(renderTargetHeight)));

            return true;
        }

        /**
         * @brief Removes `CurrentContextComponent` from all windows currently marked as active context.
         *
         * @param updateContext Frame-local update context.
         */
        void removeCurrentContext(CurrentContextQuery& currentContextQuery, entity::EntityManager<THandle>& entityManager) {
            // remove any currentcontext component
            currentContexts_.clear();
            for (auto [window, cc] : currentContextQuery) {
                currentContexts_.push_back(window.handle());
            }
            for (auto& handle : currentContexts_) {
                auto go = entityManager.entity(handle);
                if (go) {
                    go->template remove<CurrentContextComponent>();
                }
            }
        }

        /**
         * @brief Installs GLFW user-pointer data and renderTarget resize callback for a window.
         *
         * @param handle Window handle for which the listener is installed.
         */
        void installResizeListener(THandle handle, entity::EntityManager<THandle>& entityManager) noexcept {

            auto entity = entityManager.entity(handle);

            using TCommandBuffer = std::remove_cvref_t<CommandBuffer>;

            if (!entity) {
                logger_.warn("Entity was not found");
                return;
            }

            const auto* glfw = entity->template get<GLFWWindowHandleComponent>();
            if (!glfw) {
                logger_.error("Entity does not have GLFWWindowHandleComponent");
                assert(false && "Entity does not have GLFWWindowHandleComponent");
                return;
            }

            auto* wuptrComponent = entity->template get<GLFWWindowUserPointerComponent<THandle, TCommandBuffer>>();
            if (!wuptrComponent) {
                logger_.error("Entity does not have GLFWWindowUserPointerComponent");
                assert(false && "Entity does not have GLFWWindowUserPointerComponent");
                return;
            }
            auto* wuptr =  &wuptrComponent->userPointer;

            glfwSetWindowUserPointer(glfw->handle, static_cast<void*>(wuptr));

            glfwSetFramebufferSizeCallback(
                glfw->handle,
                [] (GLFWwindow* nativeHandle, const int width, const int height) {
                const auto* ptr = static_cast<GLFWWindowUserPointer<THandle, TCommandBuffer>*>(glfwGetWindowUserPointer(nativeHandle));

                if (ptr && ptr->commandBuffer) {

                    int windowWidth = 0;
                    int windowHeight = 0;

                    glfwGetWindowSize(nativeHandle, &windowWidth, &windowHeight);
                    ptr->commandBuffer->template add<WindowResizeCommand<THandle>>(
                        ptr->windowHandle,
                        WindowSize(static_cast<float>(windowWidth), static_cast<float>(windowHeight)),
                        RenderTargetSize(static_cast<float>(width), static_cast<float>(height))
                    );
                }
            });
        }


        /**
         * @brief Executes a single swap-buffers command.
         *
         * @param updateContext Frame-local update context.
         * @param cmd Swap-buffers command.
         */
        void swapBuffer(UpdateContext&, Session& session, entity::EntityManager<THandle>& entityManager, const SwapBuffersCommand<THandle>& cmd) noexcept {

            const auto entity = entityManager.entity(cmd.windowHandle);

            if (!entity) {
                logger_.warn("Entity was not found");
                return;
            }

            const auto* glfw = entity->template get<GLFWWindowHandleComponent>();

            if (!glfw) {
                logger_.error("Entity does not have GLFWWindowHandleComponent");
                assert(false && "Entity does not have GLFWWindowHandleComponent");
                return;
            }

#if HELIOS_DEBUG
            assert((session.state<EngineState>() != EngineState::Booting) &&
                "GLFWSwapBuffersSystem should not be running during boot");
            assert(glfw->handle && "GLFWWindowComponent has no native handle");
#endif
            glfwSwapBuffers(glfw->handle);
        }


        /**
         * @brief Creates all windows queued during command submission.
         *
         * @param updateContext Frame-local update context.
         *
         * @return `true` if at least one window was created in this flush; otherwise `false`.
         */
        bool createWindows(
            UpdateContext& updateContext,
            CurrentContextQuery& currentContextQuery,
            entity::EntityManager<THandle>& entityManager,
            CommandBuffer& commandBuffer
        ) noexcept {
            if (windowCreateCommands_.empty()) {
                return false;
            }
            for (const auto& windowCreateCommand  : windowCreateCommands_) {
                const bool isContextAvailable = createWindow(
                    updateContext,
                    currentContextQuery,
                    entityManager,
                    windowCreateCommand,
                    commandBuffer
                );
                if (!isContextAvailable) {
                    logger_.error("Failed to create window");
                    assert(false && "Failed to create window");
                }
            }

            windowCreateCommands_.clear();
            return true;
        }

        /**
         * @brief Applies queued resize commands to window components.
         *
         * @details Applies queued resize commands to window components.
         * This will also affect the underlying renderTargets, for as long
         * as the specific windows are bound to a renderTarget.
         *
         */
        void resizeWindows(
            entity::EntityManager<THandle>& entityManager,
            entity::EntityManager<RenderTargetHandle>& renderTargetEntityManager) noexcept {

            if (pendingResizeCommands_.empty()) {
                return;
            }

            for (const auto& [windowHandle, windowSize, renderTargetSize]: pendingResizeCommands_) {

                if (!windowHandle.isValid()) {
                    continue;
                }

                if (auto entity = entityManager.entity(windowHandle)) {

                    if (auto* wsc = entity->template get<Size2DComponent>()) {
                        entity->track(wsc)->setValue(windowSize);
                    }
                    if (auto* fbc =  entity->template get<RenderTargetBindingComponent>()) {
                        auto renderTargetHandle = fbc->targetHandle();
                        auto renderTarget = renderTargetEntityManager.entity(renderTargetHandle);
                        auto fsc = renderTarget->template get<Size2DComponent>();

                        logger_.info("Setting renderTarget size to {0},{1}", renderTargetSize[0], renderTargetSize[1]);
                        renderTarget->track(fsc)->setValue(renderTargetSize);
                    }
                }

            }

            pendingResizeCommands_.clear();
        }

        /**
         * @brief Processes all queued swap-buffers commands.
         *
         * @param updateContext Frame-local update context.
         */
        void swapBuffers(UpdateContext& updateContext, Session& session, entity::EntityManager<THandle>& entityManager) noexcept {
            if (pendingBufferSwaps_.empty()) {
                return;
            }
            for (const auto& swapBufferCommand : pendingBufferSwaps_) {
                swapBuffer(updateContext, session, entityManager, swapBufferCommand);
            }
            pendingBufferSwaps_.clear();
        }

        /**
         * @brief Polls GLFW events if requested by a poll-events command.
         *
         * @param updateContext Frame-local update context.
         */
        void pollEvents(UpdateContext&) noexcept {
            if (!pollEvents_) {
                return;
            }

            glfwPollEvents();
            pollEvents_ = false;
        }

        /**
         * @brief Destroys all windows queued for closing.
         *
         * @param updateContext Frame-local update context.
         */
        void closeWindows(entity::EntityManager<THandle>& entityManager) noexcept {
            if (pendingCloseCommands_.empty()) {
                return;
            }

            for (const auto& cmd : pendingCloseCommands_) {
                auto entity = entityManager.entity(cmd.windowHandle);

                if (!entity) {
                    logger_.warn("Entity was not found");
                    continue;
                }

                const auto* glfw = entity->template get<GLFWWindowHandleComponent>();
                if (!glfw) {
                    logger_.warn("Entity does not have GLFWWindowHandleComponent");
                    continue;
                }

                glfwDestroyWindow(glfw->handle);
                [[maybe_unused]] const bool destroyed = entityManager.destroy(cmd.windowHandle);
                assert(destroyed && "Failed to destroy entity");
            }

            pendingCloseCommands_.clear();
        }


        /**
         * @brief Terminates GLFW and queues a shutdown state transition request.
         *
         * @param updateContext Frame-local update context.
         */
        void shutdown(UpdateContext&, Session& session, CommandBuffer& commandBuffer) noexcept {

            glfwTerminate();

            commandBuffer.template add<StateCommand<EngineState>>(
               StateTransitionRequest<EngineState>(
                   session.state<EngineState>(),
                   EngineStateTransitionId::ShutdownRequest
               )
           );


        }

        public:




        /**
         * @brief Processes queued platform/window work for the current frame.
         *
         * @param updateContext Frame-local update context.
         */
        bool execute(
            UpdateContext& updateContext,
            CurrentContextQuery currentContextQuery,
            RuntimeEnvironment& runtimeEnvironment,
            Session& session,
            entity::EntityManager<THandle>& entityManager,
            entity::EntityManager<RenderTargetHandle>& renderTargetEntityManager,
            CommandBuffer& commandBuffer, RenderBackend& renderBackend)  noexcept {

            if (shouldShutdown_) {
                shutdown(updateContext, session, commandBuffer);
                return true;
            }

            if (initPlatform(updateContext, runtimeEnvironment, session, renderBackend)) {
                commandBuffer.template add<StateCommand<EngineState>>(
                StateTransitionRequest<EngineState>(
                    session.template state<EngineState>(),
                    EngineStateTransitionId::BootRequest
                ));
            }
            pollEvents(updateContext);
            const bool isContextAvailable = createWindows(updateContext, currentContextQuery, entityManager, commandBuffer);

            if (!renderBackend.isInitialized() && isContextAvailable) {
                if (renderBackend.finalizeSetup()) {
                    runtimeEnvironment.setGPUReady();
                }
            }

            resizeWindows(entityManager, renderTargetEntityManager);
            closeWindows(entityManager);
            swapBuffers(updateContext, session, entityManager);

            return true;
        }

        /**
         * @brief Marks that platform events should be polled in the next `flush(...)`.
         *
         * @param command Poll-events marker command.
         *
         * @return `true` when the command was accepted.
         */
        bool submit(PollEventsCommand&&) noexcept {
            pollEvents_ = true;
            return true;
        }

        /**
         * @brief Marks platform initialization for execution during the next `flush(...)`.
         *
         * @param command Platform-init marker command.
         *
         * @return `true` when the command was accepted.
         */
        bool submit(PlatformInitCommand&&) noexcept {
            assert(!initialized_ && "Application was already initialized.");
            shouldInit_ = true;
            return true;
        }

        /**
         * @brief Queues a window creation request.
         *
         * @param command Window creation command.
         *
         * @return `true` when the command was queued.
         */
        bool submit(WindowCreateCommand<THandle>&& command)  noexcept {
            windowCreateCommands_.push_back(std::move(command));
            return true;
        }

        /**
         * @brief Queues a buffer-swap request for a specific window.
         *
         * @param command Swap-buffers command.
         *
         * @return `true` when the command was queued.
         */
        bool submit(SwapBuffersCommand<THandle>&& command)  noexcept {
            pendingBufferSwaps_.push_back(std::move(command));
            return true;
        }

        /**
         * @brief Stores the latest resize request per window entity index.
         *
         * @param command Window resize command.
         *
         * @return `true` when the command was stored.
         */
        bool submit(WindowResizeCommand<THandle>&& command)  noexcept {
            const auto idx = command.windowHandle.entityId();

            if (pendingResizeCommands_.size() <= idx) {
                pendingResizeCommands_.resize(idx + 1);
            }

            pendingResizeCommands_[idx] = std::move(command);
            return true;
        }

        /**
         * @brief Queues a window-close request.
         *
         * @param command Window-close command.
         *
         * @return `true` when the command was queued.
         */
        bool submit(WindowCloseCommand<THandle>&& command)  noexcept {
            pendingCloseCommands_.push_back(std::move(command));
            return true;
        }

        /**
         * @brief Marks platform shutdown for execution during the next `flush(...)`.
         *
         * @param command Shutdown marker command.
         *
         * @return `true` when the command was accepted.
         */
        bool submit(ShutdownCommand&&)  noexcept {
            shouldShutdown_ = true;
            return true;
        }

        /**
         * @brief Registers this manager as handler for supported platform/window commands.
         *
         * @param commandHandlerRegistry Registry used for command-handler registration.
         */
        bool init(ecs::command::CommandHandlerRegistry& commandHandlerRegistry) noexcept {

            commandHandlerRegistry.template handleCommands<
                WindowCreateCommand<THandle>,
                PlatformInitCommand,
                WindowResizeCommand<THandle>,
                SwapBuffersCommand<THandle>,
                PollEventsCommand,
                WindowCloseCommand<THandle>,
                ShutdownCommand
            >(*this);

            return true;
        }

        void reset() {
            /*intentionally noop*/
        }
    };



}
