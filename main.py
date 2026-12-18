import json
import os
from pathlib import Path
import discord
from discord import app_commands
from discord.ext import commands

DATA_FILE = Path("elo_data.txt")
DEFAULT_ELO = 1200
DEFAULT_K_FACTOR = 64
GAMEMODES = ("rapid", "blitz", "bullet")

GAMEMODE_LABELS = {
    "rapid": "Rapid",
    "blitz": "Blitz",
    "bullet": "Bullet",
}


def default_player_record() -> dict:
    return {
        "modes": {
            "rapid": {"elo": DEFAULT_ELO, "streak": 0},
            "blitz": {"elo": DEFAULT_ELO, "streak": 0},
            "bullet": {"elo": DEFAULT_ELO, "streak": 0},
        }
    }


class EloStore:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.k_factor: int = DEFAULT_K_FACTOR
        self.players: dict[str, dict] = {}
        self.live_boards: list[dict] = []
        self.load()

    def load(self) -> None:
        if not self.path.exists():
            self.save()
            return
        try:
            raw = self.path.read_text(encoding="utf-8").strip()
            if not raw:
                return
            data = json.loads(raw)
            self.k_factor = int(round(float(data.get("k_factor", DEFAULT_K_FACTOR))))
            self.live_boards = list(data.get("live_boards", []))

            loaded_players = data.get("players", {})
            self.players = {}
            for uid, stats in loaded_players.items():
                record = default_player_record()
                if isinstance(stats, dict) and "modes" in stats:
                    for mode in GAMEMODES:
                        m_data = stats.get("modes", {}).get(mode, {})
                        record["modes"][mode] = {
                            "elo": max(100, int(round(float(m_data.get("elo", DEFAULT_ELO))))),
                            "streak": int(m_data.get("streak", 0)),
                        }
                elif isinstance(stats, dict):
                    # Kompatibilita so starsim jedno-modovym formatom
                    legacy_elo = max(100, int(round(float(stats.get("elo", DEFAULT_ELO)))))
                    legacy_streak = int(stats.get("streak", 0))
                    record["modes"]["rapid"] = {"elo": legacy_elo, "streak": legacy_streak}
                self.players[str(uid)] = record
        except Exception:
            pass

    def save(self) -> None:
        payload = {
            "k_factor": self.k_factor,
            "players": self.players,
            "live_boards": self.live_boards,
        }
        self.path.write_text(json.dumps(payload, indent=2), encoding="utf-8")

    def get_or_create_player(self, user_id: int) -> dict:
        key = str(user_id)
        if key not in self.players:
            self.players[key] = default_player_record()
        return self.players[key]

    def get_mode_stats(self, user_id: int, mode: str) -> dict:
        player = self.get_or_create_player(user_id)
        return player["modes"][mode]

    def set_elo(self, user_id: int, mode: str, new_elo: int) -> int:
        m_stats = self.get_mode_stats(user_id, mode)
        clamped = max(100, int(new_elo))
        m_stats["elo"] = clamped
        m_stats["streak"] = 0
        self.save()
        return clamped

    def set_k_factor(self, new_k: int) -> int:
        self.k_factor = max(1, min(300, int(new_k)))
        self.save()
        return self.k_factor

    # outcome: "p1" = vyhra hrac 1, "p2" = vyhra hrac 2, "draw" = remiza
    def apply_match(self, p1_id: int, p2_id: int, mode: str, outcome: str) -> tuple[int, int]:
        s1 = self.get_mode_stats(p1_id, mode)
        s2 = self.get_mode_stats(p2_id, mode)

        elo1 = int(s1["elo"])
        elo2 = int(s2["elo"])

        expected1 = 1.0 / (1.0 + 10.0 ** ((elo2 - elo1) / 400.0))
        expected2 = 1.0 - expected1

        if outcome == "p1":
            score1 = 1.0
            s1["streak"] = int(s1["streak"]) + 1
            s2["streak"] = 0
        elif outcome == "p2":
            score1 = 0.0
            s2["streak"] = int(s2["streak"]) + 1
            s1["streak"] = 0
        else:
            score1 = 0.5
            s1["streak"] = 0
            s2["streak"] = 0

        score2 = 1.0 - score1

        delta1 = int(round(self.k_factor * (score1 - expected1)))
        delta2 = int(round(self.k_factor * (score2 - expected2)))

        s1["elo"] = max(100, elo1 + delta1)
        s2["elo"] = max(100, elo2 + delta2)

        self.save()
        return delta1, delta2

    def average_elo(self, player: dict) -> int:
        total = sum(int(player["modes"][m]["elo"]) for m in GAMEMODES)
        return int(round(total / len(GAMEMODES)))

    def best_mode_elo(self, player: dict) -> tuple[int, str]:
        best_mode = max(GAMEMODES, key=lambda m: int(player["modes"][m]["elo"]))
        return int(player["modes"][best_mode]["elo"]), best_mode

    def format_leaderboard(self, board_type: str) -> str:
        title_map = {
            "rapid": "Šachový rebríček — Rapid",
            "blitz": "Šachový rebríček — Blitz",
            "bullet": "Šachový rebríček — Bullet",
            "average": "Šachový rebríček — Average (priemer)",
            "overall": "Šachový rebríček — Overall (najvyššie Elo)",
        }
        header = f"**{title_map.get(board_type, 'Šachový rebríček')}**"

        if not self.players:
            return f"{header}\nZatiaľ nie sú uložení žiadni hráči."

        entries: list[tuple[str, int, str]] = []
        for uid, player in self.players.items():
            if board_type in GAMEMODES:
                m_stats = player["modes"][board_type]
                elo_val = int(m_stats["elo"])
                streak_val = int(m_stats["streak"])
                extra = f" 🔥{streak_val}" if streak_val > 2 else ""
                entries.append((uid, elo_val, extra))
            elif board_type == "average":
                avg_val = self.average_elo(player)
                entries.append((uid, avg_val, ""))
            elif board_type == "overall":
                peak_val, peak_mode = self.best_mode_elo(player)
                mode_name = GAMEMODE_LABELS[peak_mode]
                entries.append((uid, peak_val, f" ({mode_name})"))

        entries.sort(key=lambda item: item[1], reverse=True)

        lines = [header]
        for idx, (uid, elo_val, extra) in enumerate(entries, start=1):
            lines.append(f"{idx}. <@{uid}>{extra} — **{elo_val}**")

        return "\n".join(lines)

    def add_live_board(self, channel_id: int, message_id: int, board_type: str) -> None:
        self.live_boards.append(
            {
                "channel_id": channel_id,
                "message_id": message_id,
                "board_type": board_type,
            }
        )
        self.save()


def fmt_delta(val: int) -> str:
    return f"+{val}" if val >= 0 else f"{val}"


def is_admin_interaction(interaction: discord.Interaction) -> bool:
    if isinstance(interaction.user, discord.Member):
        return interaction.user.guild_permissions.administrator
    return False


intents = discord.Intents.default()
bot = commands.Bot(command_prefix="!", intents=intents)
store = EloStore(DATA_FILE)


async def refresh_live_leaderboards() -> None:
    if not store.live_boards:
        return

    remaining: list[dict] = []
    for item in store.live_boards:
        ch_id = int(item["channel_id"])
        msg_id = int(item["message_id"])
        b_type = str(item.get("board_type", "overall"))
        channel = bot.get_channel(ch_id)
        if channel is None:
            try:
                channel = await bot.fetch_channel(ch_id)
            except Exception:
                remaining.append(item)
                continue

        if not isinstance(channel, (discord.TextChannel, discord.Thread)):
            remaining.append(item)
            continue

        try:
            msg = await channel.fetch_message(msg_id)
            await msg.edit(content=store.format_leaderboard(b_type))
            remaining.append(item)
        except discord.NotFound:
            # Sprava bola zmazana, dalej ju neaktualizujeme
            pass
        except Exception:
            remaining.append(item)

    if len(remaining) != len(store.live_boards):
        store.live_boards = remaining
        store.save()


@bot.event
async def on_ready() -> None:
    await bot.tree.sync()
    await refresh_live_leaderboards()
    print(f"Prihlaseny ako {bot.user} (ID: {bot.user.id})")


@bot.tree.command(name="result", description="Zapis vysledok sachovej partie")
@app_commands.describe(
    gamemode="Herny mod (rapid, blitz, bullet)",
    player1="Prvy hrac (@ping)",
    player2="Druhy hrac (@ping)",
    winner="Kto vyhral alebo remiza",
)
@app_commands.choices(
    gamemode=[
        app_commands.Choice(name="Rapid", value="rapid"),
        app_commands.Choice(name="Blitz", value="blitz"),
        app_commands.Choice(name="Bullet", value="bullet"),
    ],
    winner=[
        app_commands.Choice(name="Player 1", value="p1"),
        app_commands.Choice(name="Player 2", value="p2"),
        app_commands.Choice(name="Draw (Remiza)", value="draw"),
    ],
)
async def result_cmd(
    interaction: discord.Interaction,
    gamemode: app_commands.Choice[str],
    player1: discord.User,
    player2: discord.User,
    winner: app_commands.Choice[str],
) -> None:
    if player1.id == player2.id:
        await interaction.response.send_message(
            "Hráč nemôže hrať sám proti sebe.",
            ephemeral=True,
        )
        return

    mode = gamemode.value
    mode_label = GAMEMODE_LABELS[mode]
    store.get_or_create_player(player1.id)
    store.get_or_create_player(player2.id)

    choice_val = winner.value
    if choice_val == "p1":
        headline = f"Vyhral **Player 1** ({player1.mention}) — mód **{mode_label}**"
    elif choice_val == "p2":
        headline = f"Vyhral **Player 2** ({player2.mention}) — mód **{mode_label}**"
    else:
        headline = f"Partia skončila **remízou** — mód **{mode_label}**"

    d1, d2 = store.apply_match(player1.id, player2.id, mode, choice_val)
    s1 = store.get_mode_stats(player1.id, mode)
    s2 = store.get_mode_stats(player2.id, mode)

    text = (
        f"{headline}\n"
        f"{player1.mention}: **{int(s1['elo'])}** ({fmt_delta(d1)})\n"
        f"{player2.mention}: **{int(s2['elo'])}** ({fmt_delta(d2)})"
    )
    await interaction.response.send_message(text)
    await refresh_live_leaderboards()


@bot.tree.command(name="setelo", description="Admin: nastav hracovi Elo pre zvoleny mod")
@app_commands.describe(
    gamemode="Herny mod (rapid, blitz, bullet)",
    player="Hrac (@ping)",
    elo="Nove cele Elo (napr. 1200)",
)
@app_commands.choices(
    gamemode=[
        app_commands.Choice(name="Rapid", value="rapid"),
        app_commands.Choice(name="Blitz", value="blitz"),
        app_commands.Choice(name="Bullet", value="bullet"),
    ]
)
async def setelo_cmd(
    interaction: discord.Interaction,
    gamemode: app_commands.Choice[str],
    player: discord.User,
    elo: int,
) -> None:
    if not is_admin_interaction(interaction):
        await interaction.response.send_message(
            "Tento príkaz môžu použiť iba administrátori.",
            ephemeral=True,
        )
        return

    mode = gamemode.value
    new_val = store.set_elo(player.id, mode, elo)
    await interaction.response.send_message(
        f"Hráčovi {player.mention} bolo v móde **{GAMEMODE_LABELS[mode]}** nastavené Elo na **{new_val}**."
    )
    await refresh_live_leaderboards()


@bot.tree.command(name="setkfactor", description="Admin: zmen K-faktor (predvolene 64)")
@app_commands.describe(
    kfactor="Nova cela hodnota K-faktora (napr. 64)",
)
async def setkfactor_cmd(
    interaction: discord.Interaction,
    kfactor: int,
) -> None:
    if not is_admin_interaction(interaction):
        await interaction.response.send_message(
            "Tento príkaz môžu použiť iba administrátori.",
            ephemeral=True,
        )
        return

    new_k = store.set_k_factor(kfactor)
    await interaction.response.send_message(
        f"Nový **K-faktor** bol nastavený na **{new_k}**."
    )


@bot.tree.command(name="stats", description="Zobraz Elo hraca v Rapid, Blitz, Bullet a priemer")
@app_commands.describe(
    player="Hrac (@ping)",
)
async def stats_cmd(
    interaction: discord.Interaction,
    player: discord.User,
) -> None:
    record = store.get_or_create_player(player.id)
    rapid_elo = int(record["modes"]["rapid"]["elo"])
    blitz_elo = int(record["modes"]["blitz"]["elo"])
    bullet_elo = int(record["modes"]["bullet"]["elo"])
    avg_elo = store.average_elo(record)

    text = (
        f"**Štatistiky hráča {player.mention}**\n"
        f"• Rapid: **{rapid_elo}**\n"
        f"• Blitz: **{blitz_elo}**\n"
        f"• Bullet: **{bullet_elo}**\n"
        f"• Average Elo: **{avg_elo}**"
    )
    await interaction.response.send_message(text)


@bot.tree.command(name="leaderboard", description="Zobraz rebricek podla zvoleneho modu alebo rezimu")
@app_commands.describe(
    typ="Vyber rapid, blitz, bullet, average alebo overall",
)
@app_commands.choices(
    typ=[
        app_commands.Choice(name="Rapid", value="rapid"),
        app_commands.Choice(name="Blitz", value="blitz"),
        app_commands.Choice(name="Bullet", value="bullet"),
        app_commands.Choice(name="Average (priemer z 3 módov)", value="average"),
        app_commands.Choice(name="Overall (najvyššie Elo + mód)", value="overall"),
    ]
)
async def leaderboard_cmd(
    interaction: discord.Interaction,
    typ: app_commands.Choice[str],
) -> None:
    await interaction.response.send_message(store.format_leaderboard(typ.value))


@bot.tree.command(name="liveleaderboard", description="Vytvor zivy rebricek, ktory sa sam aktualizuje pri zmene Elo")
@app_commands.describe(
    typ="Aky rebricek ma zivy odkaz sledovat (predvolene overall)",
)
@app_commands.choices(
    typ=[
        app_commands.Choice(name="Overall (najvyššie Elo + mód)", value="overall"),
        app_commands.Choice(name="Average (priemer z 3 módov)", value="average"),
        app_commands.Choice(name="Rapid", value="rapid"),
        app_commands.Choice(name="Blitz", value="blitz"),
        app_commands.Choice(name="Bullet", value="bullet"),
    ]
)
async def liveleaderboard_cmd(
    interaction: discord.Interaction,
    typ: app_commands.Choice[str] | None = None,
) -> None:
    board_type = typ.value if typ is not None else "overall"
    content = store.format_leaderboard(board_type)
    await interaction.response.send_message(content)
    msg = await interaction.original_response()
    if interaction.channel_id is not None:
        store.add_live_board(interaction.channel_id, msg.id, board_type)


@bot.tree.command(name="commands", description="Zobraz zoznam vsetkych prikazov a ich opravneni")
async def commands_cmd(interaction: discord.Interaction) -> None:
    text = (
        "**Zoznam príkazov**\n"
        "• `/result` — Zapíše výsledok partie v móde Rapid, Blitz alebo Bullet *(Pre všetkých)*\n"
        "• `/stats` — Ukáže Elo hráča v Rapid, Blitz, Bullet a Average *(Pre všetkých)*\n"
        "• `/leaderboard` — Ukáže rebríček pre Rapid, Blitz, Bullet, Average alebo Overall *(Pre všetkých)*\n"
        "• `/liveleaderboard` — Vytvorí živý rebríček aktualizovaný po zmene Elo *(Pre všetkých)*\n"
        "• `/commands` — Ukáže tento zoznam príkazov *(Pre všetkých)*\n"
        "• `/setelo` — Nastaví hráčovi celé Elo pre zvolený mód *(Admin only)*\n"
        "• `/setkfactor` — Zmení K-faktor (aktuálne základ `64`) *(Admin only)*"
    )
    await interaction.response.send_message(text)


def main() -> None:
    token = os.getenv("DISCORD_TOKEN")
    if not token:
        raise RuntimeError("Chyba premenna prostredia DISCORD_TOKEN")
    bot.run(token)


if __name__ == "__main__":
    main()
