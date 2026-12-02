// Exchange tables and opaque host-owned objects with script code.

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include "EzEngine.h"
#include "EzRuntime.h"

namespace {
    struct Player {
        std::string name;
        int health = 100;
    };

    int requireInt(const StackValue& value) {
        if (!std::holds_alternative<int>(value)) {
            throw std::runtime_error("example expected an integer");
        }
        return std::get<int>(value);
    }

    void requireOk(const EzCallResult& result) {
        if (!result.ok) {
            throw std::runtime_error(result.error ? result.error->message : "unknown script error");
        }
    }
}

int main() {
    try {
        EzEngine engine;
        const auto program = engine.compile(R"(
word collect-scores 0
    [ 10 20 30 ]
end

word heal-player 2
    player-heal
end
)", "values.ez");

        auto player = std::make_shared<Player>(Player{"Ada", 40});
        EzRuntime runtime = engine.createRuntime(program);

        runtime.registerHostFunction("player-heal", 2, [&player](const std::vector<StackValue>& args) {
            if (!std::holds_alternative<EzUserDataPtr>(args[0])) {
                throw std::runtime_error("player-heal expected userdata");
            }
            const auto userdata = std::get<EzUserDataPtr>(args[0]);
            if (!userdata || userdata->typeName != "Player") {
                throw std::runtime_error("player-heal expected Player userdata");
            }

            // Keep the type check close to the trust boundary. Never cast an
            // arbitrary opaque handle without checking its type name first.
            (void)userdata;
            player->health += requireInt(args[1]);
            return std::vector<StackValue>{StackValue{player->health}};
        });

        requireOk(runtime.pcallInitialize());

        const auto scores = runtime.pcallWord("collect-scores");
        requireOk(scores);
        const auto table = std::get<EzTablePtr>(scores.values.at(0));
        std::cout << "script returned " << table->arrayEntryCount() << " scores\n";

        const auto health = runtime.pcallWord("heal-player", {
            StackValue{std::make_shared<EzUserData>(EzUserData{
                .handle = player,
                .typeName = "Player"
            })},
            StackValue{15}
        });
        requireOk(health);
        std::cout << player->name << " health = " << requireInt(health.values.at(0)) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "embed_values: " << e.what() << '\n';
        return 1;
    }
}
