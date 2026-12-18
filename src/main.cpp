import json
import os
from pathlib import Path
import discord
from discord import app_commands
from discord.ext import commands

DATA_FILE = Path("elo_data.txt")
DEFAULT_ELO = 1200.0
DEFAULT_K_FACTOR = 12.0


class EloStore:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.k_factor: float = DEFAULT_K_FACTOR
        self.players: dict[str, dict[str, float | int]] = {}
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
            self.k_factor = float(data.get("k_factor", DEFAULT_K_FACTOR))
            loaded_players = data.get("players", {})
            self.players = {}
            for uid, stats in loaded_players.items():
                self.players[str(uid)] = {
                    "elo": float(stats.get("elo", DEFAULT_ELO)),
                    "streak": int(stats.get("streak", 0)),
                }
        except Exception:
            pass

    def save(self) -> None:
        payload = {
            "k_factor": self.k_factor,
            "players": self.players,
        }
        self.path.write_text(json.dumps(payload, indent=2), encoding="utf-8")

    def get_or_create(self, user_id: int) -> dict[str, float | int]:
        key = str(user_id)
        if key not in self.players:
            self.players[key] = {"elo": DEFAULT_ELO, "streak": 0}
        return self.players[key]

    def set_elo(self, user_id: int, new_elo: float) -> float:
        entry = self.get_or_create(user_id)
        clamped = max(100.0, float(new_elo))
        entry["elo"] = clamped
        entry["streak"] = 0
        self.save()
        return clamped

    def set_k_factor(self, new_k: float) -> float:
        self.k_factor = max(1.0, min(200.0, float(new_k)))
        self.save()
        return self.k_factor

    # outcome: "p1" = vyhra hrac 1, "p2" = vyhra hrac 2, "draw" = remiza
    def apply_match(self, p1_id: int, p2_id: int, outcome: str) -> tuple[float, float]:
        s1 = self.get_or_create(p1_id)
        s2 = self.get_or_create(p2_id)

        elo1 = float(s1["elo"])
        elo2 = float(s2["elo"])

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

        delta1 = round(self.k_factor * (score1 - expected1), 1)
        delta2 = round(self.k_factor * (score2 - expected2), 1)

        s1["elo"] = max(100.0, round(elo1 + delta1, 1))
        s2["elo"] = max(100.0, round(elo2 + delta2, 1))

        self.save()
        return delta1, delta2

    def sorted_leaderboard(self) -> list[tuple[str, float, int]]:
        rows = [
            (uid, float(st["elo"]), int(st["streak"]))
            for uid, st in self.players.items()
        ]
        rows.sort(key=lambda item: (item[1], item[2]), reverse=True)
        return rows


def fmt_num(val: float) -> str:
    return f"{val:.1f}"


def fmt_delta(val: float) -> str:
    return f"+{val:.1f}" if val >= 0 else f"{val:.1f}"


def is_admin_interaction(interaction: discord.Interaction) -> bool:
    if isinstance(interaction.user, discord.Member):
        return interaction.user.guild_permissions.administrator
    return False


intents = discord.Intents.default()
bot = commands.Bot(command_prefix="!", intents=intents)
store = EloStore(DATA_FILE)


@bot.event
async def on_ready() -> None:
    await bot.tree.sync()
    print(f"Prihlaseny ako {bot.user} (ID: {bot.user.id})")


@bot.tree.command(name="result", description="Zapis vysledok sachovej partie medzi dvoma hracmi")
@app_commands.describe(
    player1="Prvy hrac (@ping)",
    player2="Druhy hrac (@ping)",
    winner="Kto vyhral alebo remiza",
)
@app_commands.choices(
    winner=[
        app_commands.Choice(name="Player 1", value="p1"),
        app_commands.Choice(name="Player 2", value="p2"),
        app_commands.Choice(name="Draw (Remiza)", value="draw"),
    ]
)
async def result_cmd(
    interaction: discord.Interaction,
    player1: discord.User,
    player2: discord.User,
    winner: app_commands.Choice[str],
) -> None:
    if player1.id == player2.id:
        await interaction.response.send_message(
            "Hrac nemoze hrat sam proti sebe.",
            ephemeral=True,
        )
        return

    store.get_or_create(player1.id)
    store.get_or_create(player2.id)

    choice_val = winner.value
    if choice_val == "p1":
        headline = f"Vyhral **Player 1** ({player1.mention})"
    elif choice_val == "p2":
        headline = f"Vyhral **Player 2** ({player2.mention})"
    else:
        headline = "Partia skoncila **remizou**"

    d1, d2 = store.apply_match(player1.id, player2.id, choice_val)
    s1 = store.get_or_create(player1.id)
    s2 = store.get_or_create(player2.id)

    text = (
        f"{headline}\n"
        f"{player1.mention}: **{fmt_num(float(s1['elo']))}** ({fmt_delta(d1)})\n"
        f"{player2.mention}: **{fmt_num(float(s2['elo']))}** ({fmt_delta(d2)})"
    )
    await interaction.response.send_message(text)


@bot.tree.command(name="setelo", description="Admin: nastav hracovi aktualne Elo")
@app_commands.describe(
    player="Hrac (@ping)",
    elo="Nove Elo (napr. 1200)",
)
async def setelo_cmd(
    interaction: discord.Interaction,
    player: discord.User,
    elo: int,
) -> None:
    if not is_admin_interaction(interaction):
        await interaction.response.send_message(
            "Tento prikaz mozu pouzit iba administratori.",
            ephemeral=True,
        )
        return

    new_val = store.set_elo(player.id, float(elo))
    await interaction.response.send_message(
        f"Hraci {player.mention} bolo nastavene Elo na **{fmt_num(new_val)}**."
    )


@bot.tree.command(name="setkfactor", description="Admin: zmen K-faktor pre prepocet Ela")
@app_commands.describe(
    kfactor="Nova hodnota K-faktora (napr. 10 alebo 12.5)",
)
async def setkfactor_cmd(
    interaction: discord.Interaction,
    kfactor: float,
) -> None:
    if not is_admin_interaction(interaction):
        await interaction.response.send_message(
            "Tento prikaz mozu pouzit iba administratori.",
            ephemeral=True,
        )
        return

    new_k = store.set_k_factor(kfactor)
    await interaction.response.send_message(
        f"Novy **K-faktor** bol nastaveny na **{fmt_num(new_k)}**."
    )


@bot.tree.command(name="leaderboard", description="Zobraz poradie hracov podla Ela")
async def leaderboard_cmd(interaction: discord.Interaction) -> None:
    rows = store.sorted_leaderboard()
    if not rows:
        await interaction.response.send_message("Zatial nie su ulozeni ziadni hraci.")
        return

    lines = ["**Šachový rebríček (Elo)**"]
    for idx, (uid_str, elo_val, streak_val) in enumerate(rows, start=1):
        streak_part = f" 🔥{streak_val}" if streak_val > 2 else ""
        lines.append(f"{idx}. <@{uid_str}>{streak_part} — **{fmt_num(elo_val)}**")

    await interaction.response.send_message("\n".join(lines))


def main() -> None:
    token = os.getenv("DISCORD_TOKEN")
    if not token:
        raise RuntimeError("Chyba premenna prostredia DISCORD_TOKEN")
    bot.run(token)


if __name__ == "__main__":
    main()
