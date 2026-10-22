#include "runtime/RockConnection.h"

#include <array>
#include <iostream>

namespace
{
    using namespace rock::api;

    core::Api coreApi{};
    weapon::Api weaponApi{};
    collision::Api collisionApi{};
    input::Api inputApi{};
    InterfaceDescriptorV1 descriptor{};
    std::array<std::uint32_t, 16> permissions{};
    OwnerToken liveOwner{};
    unsigned registrations{};
    unsigned removals{};
    unsigned callbacks{};
    Status callbackResult{ Status::Ok };
    Status closeResult{ Status::Ok };
    bool shortWeaponTable{};
    bool supportsInput{};
    core::FrameCallback frameCallback{};
    void* frameUserData{};

    std::uint32_t& permission(InterfaceId family) { return permissions[static_cast<std::size_t>(family)]; }

    Status ROCK_CALL registerOwner(const core::Registration* request, core::Owner* owner) noexcept
    {
        if (liveOwner || std::strcmp(request->modName, "ROCK Emitters") != 0) {
            return Status::OwnerConflict;
        }
        owner->ownerToken = liveOwner = ++registrations;
        return Status::Ok;
    }

    Status ROCK_CALL unregisterOwner(OwnerToken owner) noexcept
    {
        ++removals;
        if (closeResult != Status::Ok && closeResult != Status::OwnerNotRegistered) {
            return closeResult;
        }
        if (owner != liveOwner) {
            return Status::OwnerNotRegistered;
        }
        liveOwner = 0;
        frameCallback = nullptr;
        frameUserData = nullptr;
        permissions = {};
        return closeResult;
    }

    Status ROCK_CALL bind(OwnerToken owner, InterfaceId family, std::uint32_t major,
        std::uint32_t requested) noexcept
    {
        if (owner != liveOwner || major != 2) {
            return Status::OwnerNotRegistered;
        }
        permission(family) = requested;
        return Status::Ok;
    }

    Status ROCK_CALL registerCallback(OwnerToken owner, core::FrameCallback callback,
        void* userData, std::uint64_t* token) noexcept
    {
        ++callbacks;
        *token = 0;
        if (owner != liveOwner || permission(InterfaceId::Core) != 5 ||
            permission(InterfaceId::Weapon) != 1 || permission(InterfaceId::Collision) != 1) {
            return Status::PermissionDenied;
        }
        if (callbackResult == Status::Ok) {
            frameCallback = callback;
            frameUserData = userData;
            *token = 123;
        }
        return callbackResult;
    }

    Status ROCK_CALL query(InterfaceId family, std::uint32_t major,
        std::uint32_t minor, std::uint32_t bytes,
        const InterfaceDescriptorV1** output) noexcept
    {
        *output = nullptr;
        descriptor = {};
        descriptor.interfaceId = family;
        descriptor.major = 2;
        descriptor.requiredCoreMajor = core::kMajor;
        switch (family) {
        case InterfaceId::Core:
            descriptor.table = &coreApi;
            descriptor.tableByteSize = sizeof(coreApi);
            break;
        case InterfaceId::Weapon:
            descriptor.table = &weaponApi;
            descriptor.tableByteSize = shortWeaponTable ? 8 : sizeof(weaponApi);
            break;
        case InterfaceId::Collision:
            descriptor.table = &collisionApi;
            descriptor.tableByteSize = sizeof(collisionApi);
            break;
        case InterfaceId::Input:
            if (!supportsInput) return Status::UnsupportedMajor;
            descriptor.table = &inputApi;
            descriptor.tableByteSize = sizeof(inputApi);
            break;
        default:
            return Status::UnknownInterface;
        }
        if (major != descriptor.major) return Status::UnsupportedMajor;
        if (minor > descriptor.minor) return Status::UnsupportedMinor;
        if (bytes > descriptor.tableByteSize) return Status::TableTooSmall;
        *output = &descriptor;
        return Status::Ok;
    }

    void ROCK_CALL onFrame(const core::Snapshot*, void* userData)
    {
        ++*static_cast<unsigned*>(userData);
    }
}

int main()
{
    bool ok = true;
    const auto expect = [&](bool condition, const char* message) {
        if (!condition) {
            std::cerr << message << '\n';
            ok = false;
        }
    };
    coreApi.registerConsumer = &registerOwner;
    coreApi.unregisterConsumer = &unregisterOwner;
    coreApi.bindInterface = &bind;
    coreApi.registerFrameCallback = &registerCallback;

    rock_emitters::RockConnection connection;
    unsigned frames{};
    expect(connection.connect(nullptr, &onFrame, &frames) == Status::InvalidArgument &&
        registrations == 0, "Missing discovery must not register an owner.");
    expect(connection.connect(&query, &onFrame, &frames) == Status::Ok,
        "Startup must register without waiting for a provider frame or readiness.");
    expect(connection.owner() == liveOwner && connection.callbackToken() == 123 &&
        connection.weapon() == &weaponApi && connection.collision() == &collisionApi,
        "Weapon and Collision major 2 must supply the required tables.");
    expect(callbacks == 1 && permission(InterfaceId::Core) == 5 &&
        permission(InterfaceId::Weapon) == 1 && permission(InterfaceId::Collision) == 1,
        "Only Core read/callbacks and Weapon/Collision read are required.");
    expect(connection.connect(&query, &onFrame, &frames) == Status::Ok &&
        registrations == 1 && callbacks == 1,
        "Later F4SE lifecycle messages must not register duplicate callbacks.");
    core::Snapshot snapshot{};
    if (frameCallback) frameCallback(&snapshot, frameUserData);
    expect(frames == 1, "The registered callback must receive its original userdata.");
    expect(connection.close() == Status::Ok && !liveOwner && !frameCallback &&
        !connection.weapon() && !connection.collision() &&
        connection.callbackToken() == 0,
        "Successful teardown must remove the callback and clear all borrowed tables.");

    shortWeaponTable = true;
    expect(connection.connect(&query, &onFrame, &frames) == Status::TableTooSmall &&
        !connection.owner() && !liveOwner && !connection.weapon() && callbacks == 1,
        "An incompatible table must clean up partial registration without a callback.");
    shortWeaponTable = false;

    callbackResult = Status::WrongThread;
    closeResult = Status::WrongThread;
    expect(connection.connect(&query, &onFrame, &frames) == Status::WrongThread &&
        connection.owner() == liveOwner && liveOwner != 0 && !connection.callbackToken(),
        "Wrong-thread cleanup must retain the owner for a permitted-thread retry.");
    const auto registeredBeforeRetry = registrations;
    const auto callbacksBeforeRetry = callbacks;
    expect(connection.connect(&query, &onFrame, &frames) == Status::WrongThread &&
        registrations == registeredBeforeRetry && callbacks == callbacksBeforeRetry,
        "A retained owner must be closed before attempting another registration.");
    callbackResult = Status::Ok;
    closeResult = Status::Ok;
    expect(connection.connect(&query, &onFrame, &frames) == Status::Ok &&
        registrations == registeredBeforeRetry + 1 && connection.callbackToken() == 123,
        "A permitted-thread retry must recover rather than remain stuck in Client::Busy.");

    closeResult = Status::WrongThread;
    expect(connection.close() == Status::WrongThread && connection.callbackToken() == 123 &&
        connection.owner() == liveOwner && frameCallback && connection.weapon(),
        "Failed teardown must preserve a live callback and its tables.");
    closeResult = Status::OwnerNotRegistered;
    expect(connection.close() == Status::Ok && !connection.owner() &&
        !connection.callbackToken() && !connection.weapon(),
        "An already removed owner must complete local teardown.");
    const auto removedBeforeClose = removals;
    expect(connection.close() == Status::Ok && removals == removedBeforeClose,
        "Closing a disconnected consumer must be harmless.");
    supportsInput = true;
    expect(connection.connect(&query, &onFrame, &frames) == Status::Ok && connection.input() == &inputApi &&
        permission(InterfaceId::Input) == 3,
        "Automatic emitter control binds Input with both read and write permissions.");
    expect(connection.close() == Status::Ok && !connection.input(), "Input table is cleared with its owner.");
    supportsInput = false;
    expect(connection.connect(&query, &onFrame, &frames) == Status::Ok && !connection.input(),
        "A missing Input table must not disable reticle and muzzle services.");
    expect(connection.close() == Status::Ok, "A session without Input closes normally.");
    return ok ? 0 : 1;
}
