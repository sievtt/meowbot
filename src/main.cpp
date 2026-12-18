#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <dpp/dpp.h>

struct PlayerStats {
    double elo = 1200.0;
    int streak = 0; // aktualna seria vyhier
};

class EloStore {
public:
    explicit EloStore(std::string file_path) : path_(std::move(file_path)) {
        load();
    }

    double get_k_factor() const {
        return k_factor_;
    }

    void set_k_factor(double new_k) {
        k_factor_ = std::clamp(new_k, 1.0, 200.0);
        save();
    }

    PlayerStats get_or_create(dpp::snowflake user_id) {
        auto it = players_.find(user_id);
        if (it == players_.end()) {
            players_[user_id] = PlayerStats{};
        }
        return players_[user_id];
    }

    void set_elo(dpp::snowflake user_id, double new_elo) {
        auto& st = players_[user_id];
        st.elo = std::max(100.0, new_elo);
        st.streak = 0;
        save();
    }

    // outcome: 1 = vyhra hrac1, 2 = vyhra hrac2, 0 = remiza
    std::pair<double, double> apply_match(dpp::snowflake p1, dpp::snowflake p2, int outcome) {
        auto& s1 = players_[p1];
        auto& s2 = players_[p2];

        const double expected_1 = 1.0 / (1.0 + std::pow(10.0, (s2.elo - s1.elo) / 400.0));

        double score_1 = 0.5;
        if (outcome == 1) {
            score_1 = 1.0;
            s1.streak += 1;
            s2.streak = 0;
        } else if (outcome == 2) {
            score_1 = 0.0;
            s2.streak += 1;
            s1.streak = 0;
        } else {
            score_1 = 0.5;
            s1.streak = 0;
            s2.streak = 0;
        }

        const double score_2 = 1.0 - score_1;
        const double expected_2 = 1.0 - expected_1;

        const double delta_1 = std::round(k_factor_ * (score_1 - expected_1) * 10.0) / 10.0;
        const double delta_2 = std::round(k_factor_ * (score_2 - expected_2) * 10.0) / 10.0;

        s1.elo = std::max(100.0, s1.elo + delta_1);
        s2.elo = std::max(100.0, s2.elo + delta_2);

        save();
        return {delta_1, delta_2};
    }

    std::vector<std::pair<dpp::snowflake, PlayerStats>> sorted_leaderboard() const {
        std::vector<std::pair<dpp::snowflake, PlayerStats>> list(players_.begin(), players_.end());
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
            if (a.second.elo != b.second.elo) {
                return a.second.elo > b.second.elo;
            }
            return a.second.streak > b.second.streak;
        });
        return list;
    }

private:
    std::string path_;
    double k_factor_ = 12.0; // maly K-faktor -> male zmeny Ela
    std::map<dpp::snowflake, PlayerStats> players_;

    void load() {
        std::ifstream in(path_);
        if (!in.is_open()) {
            return;
        }
        std::string first_token;
        if (!(in >> first_token)) {
            return;
        }

        if (first_token == "KFACTOR") {
            double loaded_k = 12.0;
            if (in >> loaded_k) {
                k_factor_ = std::clamp(loaded_k, 1.0, 200.0);
            }
        } else {
            // Spatna kompatibilita so starsim formatom bez hlavicky KFACTOR
            try {
                uint64_t id = std::stoull(first_token);
                double elo = 1200.0;
                int streak = 0;
                if (in >> elo >> streak) {
                    players_[dpp::snowflake(id)] = PlayerStats{elo, streak};
                }
            } catch (...) {
                return;
            }
        }

        uint64_t id = 0;
        double elo = 1200.0;
        int streak = 0;
        while (in >> id >> elo >> streak) {
            players_[dpp::snowflake(id)] = PlayerStats{elo, streak};
        }
    }

    void save() const {
        std::ofstream out(path_, std::ios::trunc);
        if (!out.is_open()) {
            return;
        }
        out << "KFACTOR " << k_factor_ << "\n";
        for (const auto& [id, st] : players_) {
            out << static_cast<uint64_t>(id) << " " << st.elo << " " << st.streak << "\n";
        }
    }
};

static bool is_admin(const dpp::slashcommand_t& event) {
    return event.command.member.permissions.has(dpp::p_administrator);
}

static std::string format_num(double val) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << val;
    return oss.str();
}

static std::string format_delta(double delta) {
    std::ostringstream oss;
    if (delta >= 0.0) {
        oss << "+";
    }
    oss << std::fixed << std::setprecision(1) << delta;
    return oss.str();
}

int main() {
    const char* token_env = std::getenv("DISCORD_TOKEN");
    if (!token_env) {
        std::cerr << "Chyba premenna prostredia DISCORD_TOKEN\n";
        return 1;
    }

    EloStore store("elo_data.txt");
    dpp::cluster bot(token_env);
    bot.on_log(dpp::utility::cout_logger());

    bot.on_ready([&bot](const dpp::ready_t&) {
        if (dpp::run_once<struct register_chess_elo_commands>()) {
            dpp::slashcommand result_cmd("result", "Zapis vysledok sachovej partie medzi dvoma hracmi", bot.me.id);
            result_cmd.add_option(dpp::command_option(dpp::co_user, "player1", "Prvy hrac (@ping)", true));
            result_cmd.add_option(dpp::command_option(dpp::co_user, "player2", "Druhy hrac (@ping)", true));
            result_cmd.add_option(
                dpp::command_option(dpp::co_string, "winner", "Kto vyhral alebo remiza", true)
                    .add_choice(dpp::command_option_choice("Player 1", std::string("p1")))
                    .add_choice(dpp::command_option_choice("Player 2", std::string("p2")))
                    .add_choice(dpp::command_option_choice("Draw (Remiza)", std::string("draw")))
            );

            dpp::slashcommand setelo_cmd("setelo", "Admin: nastav hracovi aktualne Elo", bot.me.id);
            setelo_cmd.add_option(dpp::command_option(dpp::co_user, "player", "Hrac (@ping)", true));
            setelo_cmd.add_option(dpp::command_option(dpp::co_integer, "elo", "Nove Elo (napr. 1200)", true));

            dpp::slashcommand setk_cmd("setkfactor", "Admin: zmen K-faktor pre prepocet Ela", bot.me.id);
            setk_cmd.add_option(dpp::command_option(dpp::co_number, "kfactor", "Nova hodnota K-faktora (napr. 10 alebo 12.5)", true));

            dpp::slashcommand lb_cmd("leaderboard", "Zobraz poradie hracov podla Ela", bot.me.id);

            bot.global_bulk_command_create({result_cmd, setelo_cmd, setk_cmd, lb_cmd});
        }
    });

    bot.on_slashcommand([&store](const dpp::slashcommand_t& event) {
        const std::string cmd_name = event.command.get_command_name();

        if (cmd_name == "result") {
            dpp::snowflake p1 = std::get<dpp::snowflake>(event.get_parameter("player1"));
            dpp::snowflake p2 = std::get<dpp::snowflake>(event.get_parameter("player2"));
            std::string winner_choice = std::get<std::string>(event.get_parameter("winner"));

            if (p1 == p2) {
                event.reply(dpp::message("Hrac nemoze hrat sam proti sebe.").set_flags(dpp::m_ephemeral));
                return;
            }

            store.get_or_create(p1);
            store.get_or_create(p2);

            int outcome = 0;
            std::string result_text;
            if (winner_choice == "p1") {
                outcome = 1;
                result_text = "Vyhral **Player 1** (<@" + std::to_string(static_cast<uint64_t>(p1)) + ">)";
            } else if (winner_choice == "p2") {
                outcome = 2;
                result_text = "Vyhral **Player 2** (<@" + std::to_string(static_cast<uint64_t>(p2)) + ">)";
            } else {
                outcome = 0;
                result_text = "Partia skoncila **remizou**";
            }

            auto [d1, d2] = store.apply_match(p1, p2, outcome);
            auto s1 = store.get_or_create(p1);
            auto s2 = store.get_or_create(p2);

            std::string msg =
                result_text + "\n" +
                "<@" + std::to_string(static_cast<uint64_t>(p1)) + ">: **" + format_num(s1.elo) + "** (" + format_delta(d1) + ")\n" +
                "<@" + std::to_string(static_cast<uint64_t>(p2)) + ">: **" + format_num(s2.elo) + "** (" + format_delta(d2) + ")";

            event.reply(msg);
        } else if (cmd_name == "setelo") {
            if (!is_admin(event)) {
                event.reply(dpp::message("Tento prikaz mozu pouzit iba administratori.").set_flags(dpp::m_ephemeral));
                return;
            }

            dpp::snowflake target = std::get<dpp::snowflake>(event.get_parameter("player"));
            int64_t new_elo = std::get<int64_t>(event.get_parameter("elo"));

            store.set_elo(target, static_cast<double>(new_elo));
            event.reply(
                "Hraci <@" + std::to_string(static_cast<uint64_t>(target)) +
                "> bolo nastavene Elo na **" + format_num(static_cast<double>(new_elo)) + "**."
            );
        } else if (cmd_name == "setkfactor") {
            if (!is_admin(event)) {
                event.reply(dpp::message("Tento prikaz mozu pouzit iba administratori.").set_flags(dpp::m_ephemeral));
                return;
            }

            double new_k = std::get<double>(event.get_parameter("kfactor"));
            store.set_k_factor(new_k);
            event.reply(
                "Novy **K-faktor** bol nastaveny na **" + format_num(store.get_k_factor()) + "**."
            );
        } else if (cmd_name == "leaderboard") {
            auto lb = store.sorted_leaderboard();
            if (lb.empty()) {
                event.reply("Zatial nie su ulozeni ziadni hraci.");
                return;
            }

            std::string out = "**Šachový rebríček (Elo)**\n";
            for (size_t i = 0; i < lb.size(); ++i) {
                const auto& [uid, st] = lb[i];
                out += std::to_string(i + 1) + ". <@" + std::to_string(static_cast<uint64_t>(uid)) + ">";
                if (st.streak > 2) {
                    out += " 🔥" + std::to_string(st.streak);
                }
                out += " — **" + format_num(st.elo) + "**\n";
            }
            event.reply(out);
        }
    });

    bot.start(dpp::st_wait);
    return 0;
}
