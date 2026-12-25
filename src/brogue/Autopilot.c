/*
 *  Autopilot.c
 *  Brogue
 *
 *  Idle mode: the game plays itself, at an adjustable speed and in a choice of styles.
 *
 *  This file is part of Brogue.
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// Two rules keep saved games and recordings valid, because both are replays of the player's input:
//
//  1. Every action goes through a function that records the equivalent keystrokes
//     (playerMoves, apply, equip, throwCommand, manualSearch, or restOneTurn below).
//  2. Nothing here may draw from the substantive RNG while deciding what to do.
//
// Also note that confirm() answers "yes" to everything while the autopilot is running, so any
// step onto dangerous terrain has to be ruled out here, before playerMoves() is called.

#include "Rogue.h"
#include "GlobalsBase.h"
#include "Globals.h"

// From Items.c
#define MAGIC_POLARITY_BENEVOLENT   1
#define MAGIC_POLARITY_MALEVOLENT   -1

#define NEVER                   32000
#define MAX_THREATS             50
#define UNREACHABLE             30000

#define END_SCREEN_PAUSE        2500    // milliseconds to linger on each end-of-game screen
#define MAX_REST_TURNS          500     // give up on a rest that is taking longer than this
#define STUCK_STEPS             300     // steps of exploring without progress before the level counts as finished
#define MAX_CHASE_TURNS         60      // chasing monsters without attacking any
#define ABANDON_TURNS           3000    // turns without progress before the run is abandoned
#define SEARCH_SPOTS            16      // places to search for secret doors before trying something drastic
#define MAX_RETREAT_STEPS       25      // then turn and fight
#define MAX_GAS_TURNS           400     // waiting for gas to clear, per level
#define STALEMATE_TURNS         30      // turns facing an enemy with nobody hurt before moving on

enum exploreStyles {
    EXPLORE_DIVE,       // take the stairs as soon as they are known
    EXPLORE_NORMAL,     // see the whole level
    EXPLORE_THOROUGH,   // and search it for secrets
};

enum huntStyles {
    HUNT_NOTHING,       // let them come
    HUNT_AWAKE,         // close with enemies that have noticed us
    HUNT_SLEEPING,      // the same, and sneak up on sleeping ones
    HUNT_EVERYTHING,
};

enum riskStyles {
    RISK_LOW,           // drink unknown potions only when they are probably harmless
    RISK_NORMAL,        // try unknown items when healthy and alone
    RISK_HIGH,          // try them immediately
};

// "Danger" below is the damage we expect to take from the enemies in view before they are all
// dead, as a percentage of our current health.
typedef struct autopilotStyle {
    const char *key;            // for the config file and command line
    const char *name;
    const char *description;
    short restBelow;            // rest when health falls below this percentage...
    short restUntil;            // ...until it reaches this one
    short fleeBelowHealth;      // retreat below this percentage of health
    short fleeAboveDanger;      // retreat above this much danger
    short zapAboveDanger;       // use staffs above this much danger
    short throwAboveDanger;     // throw weapons above this much danger
    enum huntStyles hunting;
    enum exploreStyles exploring;
    enum riskStyles risk;
    boolean keepsDistance;      // back away from slower enemies
    boolean avoidsSleepers;     // path around sleeping monsters
    boolean waitsForCharges;    // rest until staffs recharge
    unsigned short enchants;    // item category that gets the scrolls of enchanting
} autopilotStyle;

static const autopilotStyle styles[] = {
    {"balanced",    "Balanced",         "Rests when hurt and uses whatever suits the fight.",
        60, 90,     30, 130,        40, 10,         HUNT_AWAKE,         EXPLORE_NORMAL,     RISK_NORMAL,
        false, false, false,        WEAPON | ARMOR},
    {"aggressive",  "Aggressive",       "Charges everything in sight. Rarely rests, never retreats.",
        25, 50,     0, NEVER,       90, 150,        HUNT_EVERYTHING,    EXPLORE_NORMAL,     RISK_NORMAL,
        false, false, false,        WEAPON},
    {"passive",     "Passive",          "Avoids fights, retreats early and always rests to full.",
        80, 100,    50, 60,         20, 10,         HUNT_NOTHING,       EXPLORE_NORMAL,     RISK_LOW,
        false, true, false,         ARMOR},
    {"ranged",      "Ranged",           "Throws darts and javelins and keeps its distance.",
        60, 95,     35, 110,        30, 0,          HUNT_NOTHING,       EXPLORE_NORMAL,     RISK_NORMAL,
        true, false, false,         ARMOR},
    {"mage",        "Mage",             "Staffs and wands first, then waits for them to recharge.",
        60, 95,     35, 110,        0, 15,          HUNT_NOTHING,       EXPLORE_NORMAL,     RISK_NORMAL,
        true, false, true,          STAFF},
    {"assassin",    "Assassin",         "Hunts sleeping monsters and avoids groups that are awake.",
        60, 95,     40, 80,         40, 10,         HUNT_SLEEPING,      EXPLORE_NORMAL,     RISK_NORMAL,
        false, false, false,        WEAPON},
    {"treasure",    "Treasure Hunter",  "Clears and searches every level before moving on.",
        60, 95,     30, 110,        40, 10,         HUNT_AWAKE,         EXPLORE_THOROUGH,   RISK_NORMAL,
        false, false, false,        ARMOR},
    {"speedrunner", "Speedrunner",      "Heads for the stairs and fights only when blocked.",
        30, 60,     20, 60,         40, 60,         HUNT_NOTHING,       EXPLORE_DIVE,       RISK_NORMAL,
        false, true, false,         ARMOR},
    {"gambler",     "Gambler",          "Tries every unknown potion, scroll and wand on the spot.",
        45, 80,     15, 200,        0, 20,          HUNT_AWAKE,         EXPLORE_NORMAL,     RISK_HIGH,
        false, false, false,        WEAPON | ARMOR},
};

#define STYLE_COUNT ((short) (sizeof(styles) / sizeof(styles[0])))

static const struct {
    const char *name;
    short turnDelay;    // milliseconds per turn; 0 is as fast as possible
} speeds[AUTOPILOT_SPEED_COUNT] = {
    {"0.25x", 400}, {"0.5x", 200}, {"1x", 100}, {"2x", 50}, {"4x", 25}, {"8x", 12}, {"Max", 0}
};

#define NORMAL_TURN_DELAY 100

// Lives outside of `rogue` because initializeRogue() wipes that at the start of each game.
static struct {
    boolean running;
    boolean paused;
    boolean headless;           // no display or input: run a fixed number of games and report on them
    short headlessRunsLeft;
    autopilotSettings settings;
    boolean styleFromCommandLine;
    boolean speedFromCommandLine;

    // Answers to the targeting and item prompts that the next action will raise.
    boolean hasTarget;
    pos target;

    const char *activity;       // shown on the status line
    boolean resting;            // rest turns go by faster
} ap = {
    .settings = {.style = 0, .speed = 2, .autoRestart = true},
};

// What the autopilot remembers about the current game.
static struct {
    uint64_t seed;
    short depth;
    unsigned long lastTurn;
    unsigned long arrivalTurn;      // when we reached this level
    short decisionsThisTurn;        // using the stairs, for one, takes no time
    unsigned long lastProgressTurn;
    unsigned long restTurns;        // consecutive
    unsigned long noRestUntil;
    unsigned long ignoreThreatsUntil;
    unsigned long retryItemAfter[26]; // by inventory letter, for actions that turned out to be impossible
    long progress;
    long lastThreatHealth;
    unsigned long lastThreatTurn;
    short lastHealth;               // when we last rested
    short healthLastTurn;
    boolean losingHealth;
    short stalemateTurns;
    short stalemates;               // on this level
    short retreatSteps;
    short idleDecisions;            // decisions in a row that did not take a turn
    boolean recovering;             // resting until restUntil

    // this level
    boolean finishedExploring;
    short exploreSteps;             // since the last progress
    short chaseTurns;               // since the last attack
    unsigned long noChaseUntil;
    short searchTurns;
    short searchSpots;
    pos searchedSpots[SEARCH_SPOTS];
    pos searchSpot;
    boolean takingDrasticAction;
    short gasTurns;                 // spent waiting for gas to clear
    boolean waterIsDangerous;       // something lives in it
    unsigned long lurkerSeenTurn;

    // for the report
    unsigned long attacks, throws, zaps, rests, retreats, potions, scrolls;
} mem;

typedef struct threat {
    creature *monst;
    short distance;
    int damagePerTurn;      // expected, times 100
    int turnsToKill;        // expected, times 100
    boolean awake;
    boolean ranged;
    boolean mobile;
    boolean summoner;
    boolean corrosive;      // hitting it ruins our weapon
    boolean bursts;         // harmless until it dies, and then lets out something nasty
} threat;

typedef struct threatList {
    threat list[MAX_THREATS];
    short count;
    short awakeCount;
    short adjacentCount;
    short closestAwake;     // index, or -1
    int danger;
    boolean slowerThanUs;   // everything awake is
    boolean anyRanged;
    short summoner;         // index of the closest one, or -1
} threatList;

static const autopilotStyle *style(void) {
    return &styles[ap.settings.style];
}

static short healthPercent(void) {
    return player.currentHP * 100 / max(1, player.info.maxHP);
}

static boolean hasAmulet(void) {
    return numberOfMatchingPackItems(AMULET, 0, 0, false) > 0;
}

/* ---------------------------------- Settings ---------------------------------- */

boolean autopilotIsRunning(void) {
    return ap.running && !rogue.playbackMode;
}

/// @brief Whether another game will start by itself after this one.
boolean autopilotIsUnattended(void) {
    return autopilotIsRunning() && (ap.settings.autoRestart || ap.headless);
}

boolean autopilotIsHeadless(void) {
    return ap.headless;
}

const char *autopilotStyleKey(short index) {
    return (index >= 0 && index < STYLE_COUNT) ? styles[index].key : NULL;
}

autopilotSettings autopilotGetSettings(void) {
    return ap.settings;
}

void autopilotSetSettings(const autopilotSettings *settings) {
    const autopilotSettings old = ap.settings;
    ap.settings = *settings;
    ap.settings.style = clamp(ap.settings.style, 0, STYLE_COUNT - 1);
    ap.settings.speed = clamp(ap.settings.speed, 0, AUTOPILOT_SPEED_COUNT - 1);
    // The config can be loaded again after the command line has been read.
    if (ap.styleFromCommandLine) {
        ap.settings.style = old.style;
    }
    if (ap.speedFromCommandLine) {
        ap.settings.speed = old.speed;
    }
}

boolean autopilotSetStyleByKey(const char *key) {
    for (short i = 0; i < STYLE_COUNT; i++) {
        if (!strcmp(key, styles[i].key)) {
            ap.settings.style = i;
            ap.styleFromCommandLine = true;
            return true;
        }
    }
    return false;
}

boolean autopilotSetSpeed(short speed) {
    if (speed < 1 || speed > AUTOPILOT_SPEED_COUNT) {
        return false;
    }
    ap.settings.speed = speed - 1;
    ap.speedFromCommandLine = true;
    return true;
}

void autopilotEnable(void) {
    ap.running = true;
    ap.paused = false;
}

void autopilotEnableHeadless(short runs) {
    autopilotEnable();
    ap.headless = true;
    ap.headlessRunsLeft = runs;
}

/* ---------------------------------- Pacing, input and display ---------------------------------- */

/// @brief Scales the length of an animation to the idle speed.
/// @return The new length, or 0 to skip the animation
short autopilotScaleDelay(short milliseconds) {
    if (!ap.running) {
        return milliseconds;
    }
    if (ap.headless || speeds[ap.settings.speed].turnDelay == 0) {
        return 0;
    }
    if (milliseconds <= 0) {
        return milliseconds;
    }
    // Don't let animations slow down as much as turns do.
    return max(1, (long) milliseconds * min(speeds[ap.settings.speed].turnDelay, 2 * NORMAL_TURN_DELAY) / NORMAL_TURN_DELAY);
}

static void drawStatusLine(void) {
    char buf[COLS * 2];
    const short width = COLS - mapToWindowX(0);

    if (ap.headless || rogue.gameHasEnded) {
        return;
    }
    snprintf(buf, sizeof(buf), " %s %s %s: %s", ap.paused ? "PAUSED" : "IDLE", style()->name,
             speeds[ap.settings.speed].name, ap.activity ? ap.activity : "");
    const char *help = "+/- speed  s style  space pause  esc stop ";
    for (short i = strlen(buf); i < width; i++) {
        buf[i] = ' ';
    }
    strcpy(buf + width - strlen(help), help);
    printString(buf, mapToWindowX(0), ROWS - 1, ap.paused ? &yellow : &white, &interfaceButtonColor, NULL);
}

static void eraseStatusLine(void) {
    char buf[COLS + 1];
    const short width = COLS - mapToWindowX(0);
    memset(buf, ' ', width);
    buf[width] = '\0';
    printString(buf, mapToWindowX(0), ROWS - 1, &black, &black, NULL);
}

static void changeSpeed(short amount) {
    ap.settings.speed = clamp(ap.settings.speed + amount, 0, AUTOPILOT_SPEED_COUNT - 1);
    ap.speedFromCommandLine = false;
}

static void nextStyle(void) {
    ap.settings.style = (ap.settings.style + 1) % STYLE_COUNT;
    ap.styleFromCommandLine = false;
}

static void handleInput(void) {
    rogueEvent theEvent = {0};

    nextBrogueEvent(&theEvent, false, false, true);
    if (theEvent.eventType == MOUSE_UP || theEvent.eventType == RIGHT_MOUSE_UP) {
        ap.running = false;
    } else if (theEvent.eventType == KEYSTROKE) {
        switch (theEvent.param1) {
            case '+':
            case '=':
                changeSpeed(1);
                break;
            case '-':
            case '_':
                changeSpeed(-1);
                break;
            case 's':
            case 'S':
                nextStyle();
                break;
            case ACKNOWLEDGE_KEY:
                ap.paused = !ap.paused;
                break;
            default:
                ap.running = false;
                break;
        }
    }
}

/// @brief Waits, reacting to any input. Returns early if the player takes over.
static void waitWithInput(short milliseconds) {
    do {
        const short step = min(milliseconds, 50);
        if (pauseBrogue(ap.paused ? 50 : step, PAUSE_BEHAVIOR_DEFAULT)) {
            handleInput();
            if (ap.running && rogue.gameInProgress) {
                drawStatusLine();
            }
        }
        if (!ap.paused) {
            milliseconds -= step;
        }
    } while (ap.running && (ap.paused || milliseconds > 0));
}

static void pauseBetweenTurns(void) {
    static short skippedTurns = 0;
    short delay = speeds[ap.settings.speed].turnDelay;

    if (ap.headless) {
        return;
    }
    if (ap.resting) {
        delay /= 5;
    }
    // Drawing takes longer than playing at the highest speeds, so don't draw every turn.
    if (delay < 5 && ++skippedTurns < 8) {
        return;
    }
    skippedTurns = 0;
    refreshSideBar(-1, -1, false);
    drawStatusLine();
    waitWithInput(delay);
}

/// @brief Takes the place of "press any key" on the end-of-game screens.
void autopilotPauseOnEndScreen(void) {
    if (!ap.headless) {
        waitWithInput(speeds[ap.settings.speed].turnDelay == 0 ? END_SCREEN_PAUSE / 2 : END_SCREEN_PAUSE);
    }
}

/// @brief Lets the player choose the style and speed.
/// @return True to start playing
boolean autopilotDialog(void) {
    char text[TEXT_MAX_LENGTH], line[COLS * 3], whiteEscape[5] = "", yellowEscape[5] = "", grayEscape[5] = "";
    boolean start = false, done = false;

    encodeMessageColor(whiteEscape, 0, &white);
    encodeMessageColor(yellowEscape, 0, &yellow);
    encodeMessageColor(grayEscape, 0, &gray);

    const SavedDisplayBuffer rbuf = saveDisplayBuffer();
    while (!done) {
        snprintf(text, sizeof(text), "%sIdle mode%s: the game plays itself until you press a key.\n\n",
                 yellowEscape, whiteEscape);
        for (short i = 0; i < STYLE_COUNT; i++) {
            const boolean selected = (i == ap.settings.style);
            snprintf(line, sizeof(line), "%s%s %s: %s%s\n", selected ? yellowEscape : grayEscape, selected ? ">" : " ",
                     styles[i].name, styles[i].description, whiteEscape);
            append(text, line, TEXT_MAX_LENGTH);
        }
        snprintf(line, sizeof(line), "\nSpeed: %s%s%s     Restart after each game: %s%s%s\n",
                 yellowEscape, speeds[ap.settings.speed].name, whiteEscape,
                 yellowEscape, ap.settings.autoRestart ? "yes" : "no", whiteEscape);
        append(text, line, TEXT_MAX_LENGTH);
        if (ap.settings.runs > 0) {
            snprintf(line, sizeof(line), "%sIdle games so far: %li. Deepest: %li. Most gold: %li.%s\n",
                     grayEscape, ap.settings.runs, ap.settings.bestDepth, ap.settings.bestGold, whiteEscape);
            append(text, line, TEXT_MAX_LENGTH);
        }

        // printTextBox() places buttons from right to left.
        const struct {
            const char *label;
            unsigned long hotkeys[3];
        } options[] = {
            {" Start (%senter%s) ",   {RETURN_KEY, 'A', 0}},
            {" Restart (%sr%s) ",  {'r', 'R', 0}},
            {" Slower (%s-%s) ",        {'-', '_', LEFT_ARROW}},
            {" Faster (%s+%s) ",        {'+', '=', RIGHT_ARROW}},
            {" Style (%ss%s) ",    {'s', 'S', DOWN_ARROW}},
        };
        const short optionCount = sizeof(options) / sizeof(options[0]);
        brogueButton buttons[5];
        for (short i = 0; i < optionCount; i++) {
            initializeButton(&buttons[i]);
            snprintf(buttons[i].text, sizeof(buttons[i].text), options[i].label, yellowEscape, whiteEscape);
            for (short j = 0; j < 3; j++) {
                buttons[i].hotkey[j] = options[i].hotkeys[j];
            }
        }

        restoreDisplayBuffer(&rbuf);
        switch (printTextBox(text, 11, 5, 77, &white, &interfaceBoxColor, buttons, optionCount)) {
            case 0:
                start = done = true;
                break;
            case 1:
                ap.settings.autoRestart = !ap.settings.autoRestart;
                break;
            case 2:
                changeSpeed(-1);
                break;
            case 3:
                changeSpeed(1);
                break;
            case 4:
                nextStyle();
                break;
            default:
                done = true;
                break;
        }
    }
    restoreDisplayBuffer(&rbuf);
    return start;
}

/* ---------------------------------- Terrain ---------------------------------- */

/// @brief The harmful terrain flags that we are not currently immune to.
static unsigned long terrainWeFear(void) {
    // Marsh gas is full of T_CAUSES_EXPLOSIVE_DAMAGE, but only fire sets it off.
    unsigned long flags = (T_HARMFUL_TERRAIN & ~T_CAUSES_EXPLOSIVE_DAMAGE) | T_LAVA_INSTA_DEATH | T_AUTO_DESCENT | T_IS_DF_TRAP
                          | T_IS_DEEP_WATER | T_SPONTANEOUSLY_IGNITES;
    if (player.status[STATUS_IMMUNE_TO_FIRE] > 5) {
        flags &= ~(T_IS_FIRE | T_LAVA_INSTA_DEATH | T_SPONTANEOUSLY_IGNITES);
    }
    if (player.status[STATUS_LEVITATING] > 5) {
        flags &= ~(T_LAVA_INSTA_DEATH | T_AUTO_DESCENT | T_IS_DF_TRAP | T_IS_DEEP_WATER | T_CAUSES_POISON);
    }
    if (rogue.armor && (rogue.armor->flags & ITEM_RUNIC_IDENTIFIED) && rogue.armor->enchant2 == A_RESPIRATION) {
        flags &= ~T_RESPIRATION_IMMUNITIES;
    }
    return flags;
}

/// @brief Whether we know of any of the given terrain at a location.
static boolean knownTerrain(pos loc, unsigned long flags) {
    unsigned long tFlags, tmFlags;

    if (!(pmapAt(loc)->flags & (DISCOVERED | MAGIC_MAPPED))) {
        return false;
    }
    getLocationFlags(loc.x, loc.y, &tFlags, &tmFlags, NULL, true);
    return (tFlags & flags) && !(tmFlags & TM_IS_SECRET);
}

static boolean knownTerrainNearby(pos center, short radius, unsigned long flags) {
    for (short x = center.x - radius; x <= center.x + radius; x++) {
        for (short y = center.y - radius; y <= center.y + radius; y++) {
            const pos loc = {x, y};
            if (isPosInMap(loc) && knownTerrain(loc, flags)) {
                return true;
            }
        }
    }
    return false;
}

/* ---------------------------------- Actions ---------------------------------- */

typedef struct moment {
    unsigned long absoluteTurn, playerTurn;
    short depth;
} moment;

static moment now(void) {
    return (moment) {rogue.absoluteTurnNumber, rogue.playerTurnNumber, rogue.depthLevel};
}

static boolean timePassedSince(moment then) {
    return rogue.gameHasEnded
        || then.absoluteTurn != rogue.absoluteTurnNumber
        || then.playerTurn != rogue.playerTurnNumber
        || then.depth != rogue.depthLevel;
}

static boolean restOneTurn(void) {
    rogue.justRested = true;
    recordKeystroke(REST_KEY, false, false);
    playerTurnEnded();
    return true;
}

/// @brief Moves in a direction, unless that would be dangerous.
/// @param allowed Dangerous terrain that is acceptable this time
static boolean step(enum directions dir, unsigned long allowed) {
    if (dir == NO_DIRECTION) {
        return false;
    }
    const pos loc = posNeighborInDirection(player.loc, dir);
    if (!isPosInMap(loc)) {
        return false;
    }
    const creature *monst = monsterAtLoc(loc);
    if (monst && canSeeMonster(monst) && !(monst->info.flags & MONST_RESTRICTED_TO_LIQUID)) {
        if (monst->bookkeepingFlags & MB_CAPTIVE) {
            return false; // would free it
        }
    } else if (knownTerrain(loc, terrainWeFear() & ~allowed)) {
        return false;
    }
    if (player.status[STATUS_CONFUSED] && knownTerrainNearby(player.loc, 1, T_LAVA_INSTA_DEATH | T_IS_DEEP_WATER)) {
        return false;
    }
    const moment then = now();
    playerMoves(dir);
    return timePassedSince(then);
}

static boolean attackMonster(const creature *monst) {
    for (enum directions dir = 0; dir < DIRECTION_COUNT; dir++) {
        if (posEq(posNeighborInDirection(player.loc, dir), monst->loc)) {
            const moment then = now();
            playerMoves(dir);
            if (timePassedSince(then)) {
                mem.attacks++;
                mem.chaseTurns = 0;
                return true;
            }
            return false;
        }
    }
    return false;
}

static boolean itemIsUsable(const item *theItem) {
    const short index = theItem->inventoryLetter - 'a';
    return index >= 0 && index < 26 && rogue.absoluteTurnNumber >= mem.retryItemAfter[index];
}

static boolean finishItemAction(char letter, moment then) {
    ap.hasTarget = false;
    if (timePassedSince(then)) {
        return true;
    }
    // Something prevented it. Don't try again for a while.
    if (letter >= 'a' && letter <= 'z') {
        mem.retryItemAfter[letter - 'a'] = rogue.absoluteTurnNumber + 200;
    }
    return false;
}

static boolean useItem(item *theItem) {
    const moment then = now();
    const char letter = theItem->inventoryLetter;
    const unsigned short category = theItem->category;

    ap.hasTarget = false;
    apply(theItem);
    if (!finishItemAction(letter, then)) {
        return false;
    }
    if (category == POTION) {
        mem.potions++;
    } else if (category == SCROLL) {
        mem.scrolls++;
    }
    return true;
}

static boolean zapAt(item *theItem, pos target) {
    const moment then = now();
    const char letter = theItem->inventoryLetter;

    ap.hasTarget = true;
    ap.target = target;
    apply(theItem);
    if (!finishItemAction(letter, then)) {
        return false;
    }
    mem.zaps++;
    return true;
}

static boolean throwAt(item *theItem, pos target) {
    const moment then = now();
    const char letter = theItem->inventoryLetter;

    ap.hasTarget = true;
    ap.target = target;
    throwCommand(theItem, false);
    if (!finishItemAction(letter, then)) {
        return false;
    }
    mem.throws++;
    return true;
}

static boolean equipBetterItem(item *theItem) {
    const moment then = now();
    const char letter = theItem->inventoryLetter;
    equip(theItem);
    return finishItemAction(letter, then);
}

/* ---------------------------------- Movement ---------------------------------- */

/// @brief Fills a distance map to the given goals and returns the first step toward the nearest one.
/// @param goals A grid with the value of each goal, and UNREACHABLE everywhere else
/// @param allowed Dangerous terrain that is acceptable this time
static enum directions directionToGoals(short **goals, unsigned long allowed) {
    short **costMap = allocGrid();

    populateCreatureCostMap(costMap, &player);
    autopilotAdjustExploreCosts(costMap);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            const pos loc = {x, y};
            const creature *monst = (pmapAt(loc)->flags & HAS_MONSTER) ? monsterAtLoc(loc) : NULL;
            if (monst && canSeeMonster(monst) && (monst->bookkeepingFlags & MB_CAPTIVE)) {
                costMap[x][y] = PDS_FORBIDDEN;
            } else if (goals[x][y] < UNREACHABLE) {
                costMap[x][y] = max(1, costMap[x][y]); // goals can be walked to, whatever they are
            } else if (allowed && costMap[x][y] == PDS_FORBIDDEN
                       && knownTerrain(loc, allowed) && !knownTerrain(loc, T_OBSTRUCTS_PASSABILITY | T_LAVA_INSTA_DEATH)) {
                costMap[x][y] = 30;
            }
        }
    }
    dijkstraScan(goals, costMap, true);
    freeGrid(costMap);
    return nextStep(goals, player.loc, allowed ? NULL : &player, false);
}

static boolean stepToward(pos goal, unsigned long allowed) {
    short **map = allocGrid();
    fillGrid(map, UNREACHABLE);
    map[goal.x][goal.y] = 0;
    const enum directions dir = directionToGoals(map, allowed);
    freeGrid(map);
    return step(dir, allowed);
}

/// @brief The walking distance to every location from a set of origins.
static void distancesFrom(short **map, const pos *origins, short count) {
    short **costMap = allocGrid();
    populateCreatureCostMap(costMap, &player);
    fillGrid(map, UNREACHABLE);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            if (costMap[x][y] > 0) {
                costMap[x][y] = 1;
            }
        }
    }
    for (short i = 0; i < count; i++) {
        map[origins[i].x][origins[i].y] = 0;
        costMap[origins[i].x][origins[i].y] = 1;
    }
    dijkstraScan(map, costMap, true);
    freeGrid(costMap);
}

/// @brief Called by getExploreMap() so that exploration suits the style.
void autopilotAdjustExploreCosts(short **costMap) {
    if (mem.waterIsDangerous) {
        for (short x = 0; x < DCOLS; x++) {
            for (short y = 0; y < DROWS; y++) {
                if (costMap[x][y] > 0 && knownTerrainNearby((pos) {x, y}, 1, T_IS_DEEP_WATER)) {
                    costMap[x][y] += 60;
                }
            }
        }
    }
    for (creatureIterator it = iterateCreatures(monsters); hasNextCreature(it);) {
        const creature *monst = nextCreature(&it);
        if (!canSeeMonster(monst)) {
            continue;
        }
        if (monst->bookkeepingFlags & MB_CAPTIVE) {
            costMap[monst->loc.x][monst->loc.y] = PDS_FORBIDDEN;
        } else if (style()->avoidsSleepers
                   && monst->creatureState == MONSTER_SLEEPING
                   && monstersAreEnemies(&player, monst)) {
            for (short x = monst->loc.x - 3; x <= monst->loc.x + 3; x++) {
                for (short y = monst->loc.y - 3; y <= monst->loc.y + 3; y++) {
                    if (coordinatesAreInMap(x, y) && costMap[x][y] > 0) {
                        costMap[x][y] += 40;
                    }
                }
            }
        }
    }
}

static boolean exploreOneStep(void) {
    short **map = allocGrid();
    getExploreMap(map, false);
    const enum directions dir = nextStep(map, player.loc, NULL, false);
    freeGrid(map);
    return step(dir, 0);
}

/* ---------------------------------- Threats ---------------------------------- */

static boolean isEnemyInView(const creature *monst) {
    return canSeeMonster(monst)
        && monstersAreEnemies(&player, monst)
        && !(monst->bookkeepingFlags & (MB_CAPTIVE | MB_IS_DYING | MB_HAS_DIED | MB_IS_DORMANT | MB_SUBMERGED))
        && !(monst->info.flags & (MONST_INVULNERABLE | MONST_IMMUNE_TO_WEAPONS))
        && !(cellHasTerrainFlag(monst->loc, T_OBSTRUCTS_PASSABILITY)
             && !(monst->info.flags & MONST_ATTACKABLE_THRU_WALLS));
}

static int boltDamage(const creature *monst) {
    int best = 0;
    for (short i = 0; i < 20 && monst->info.bolts[i] != BOLT_NONE; i++) {
        const bolt *theBolt = &boltCatalog[monst->info.bolts[i]];
        if (theBolt->boltEffect == BE_DAMAGE) {
            const fixpt power = theBolt->magnitude * FP_FACTOR;
            best = max(best, (staffDamageLow(power) + staffDamageHigh(power)) / 2);
        }
    }
    return best;
}

static threat assessThreat(creature *monst) {
    threat t = {.monst = monst};

    t.distance = distanceBetween(player.loc, monst->loc);
    t.awake = (monst->creatureState != MONSTER_SLEEPING);
    t.bursts = (monst->info.abilityFlags & MA_DF_ON_DEATH) && monst->info.damage.upperBound == 0
        && monst->info.DFType != DF_HOLE_POTION;
    t.corrosive = rogue.weapon && !(rogue.weapon->flags & ITEM_PROTECTED)
        && (monst->info.flags & MONST_DEFEND_DEGRADE_WEAPON);
    t.summoner = (monst->info.abilityFlags & MA_CAST_SUMMON) != 0;
    t.mobile = !(monst->info.flags & (MONST_IMMOBILE | MONST_RESTRICTED_TO_LIQUID | MONST_GETS_TURN_ON_ACTIVATION));
    t.ranged = (monst->info.bolts[0] != BOLT_NONE)
        || (monst->info.abilityFlags & (MA_ATTACKS_EXTEND | MA_CAST_SUMMON))
        || (monst->info.flags & MONST_MAINTAINS_DISTANCE);

    int damage = (monst->info.damage.lowerBound + monst->info.damage.upperBound) / 2
        * monsterDamageAdjustmentAmount(monst) / FP_FACTOR
        * hitProbability(monst, &player);
    damage = max(damage, boltDamage(monst) * 50);
    if (t.summoner) {
        damage += 200;
    }
    t.damagePerTurn = damage * 100 / max(25, monst->info.attackSpeed);
    if (rogue.mode == GAME_MODE_EASY) {
        t.damagePerTurn /= 5;
    }

    int ourDamage = (player.info.damage.lowerBound + player.info.damage.upperBound) * hitProbability(&player, monst) / 2;
    ourDamage = ourDamage * 100 / max(25, player.attackSpeed);
    if (rogue.weapon && (rogue.weapon->flags & ITEM_ATTACKS_STAGGER)) {
        ourDamage /= 2;
    } else if (rogue.weapon && (rogue.weapon->flags & ITEM_ATTACKS_QUICKLY)) {
        ourDamage *= 2;
    }
    int health = monst->currentHP;
    if (!t.awake) {
        // Sneak attacks do triple damage, or quintuple with a dagger.
        const short multiplier = (rogue.weapon && (rogue.weapon->flags & ITEM_SNEAK_ATTACK_BONUS)) ? 5 : 3;
        health = max(0, health - (player.info.damage.lowerBound + player.info.damage.upperBound) / 2 * multiplier);
    }
    t.turnsToKill = min(100 * 100, health * 100 * 100 / max(1, ourDamage));
    return t;
}

/// @brief Expected damage from fighting these enemies one after another, as a percentage of our health.
static int dangerOf(const threatList *threats, boolean includeSleeping) {
    boolean counted[MAX_THREATS] = {false};
    long elapsed = 0, damage = 0;
    short allies = 0;

    for (;;) {
        // Weakest first.
        short next = -1;
        for (short i = 0; i < threats->count; i++) {
            const threat *t = &threats->list[i];
            if (!counted[i] && (t->awake || includeSleeping)
                && (next == -1 || t->turnsToKill < threats->list[next].turnsToKill)) {
                next = i;
            }
        }
        if (next == -1) {
            break;
        }
        counted[next] = true;
        elapsed += threats->list[next].turnsToKill;
        damage += elapsed / 10 * threats->list[next].damagePerTurn / 10; // times 100
    }
    for (creatureIterator it = iterateCreatures(monsters); hasNextCreature(it);) {
        const creature *monst = nextCreature(&it);
        if (monst->creatureState == MONSTER_ALLY && distanceBetween(monst->loc, player.loc) < 10) {
            allies++;
        }
    }
    // Damage is in hundredths of a point, so this comes out as a percentage.
    return min(NEVER - 1, damage * 2 / (2 + allies) / max(1, player.currentHP));
}

/// @brief Deals with bloats that we can't or didn't pop from a distance.
static boolean handleBloats(const threatList *threats) {
    for (short i = 0; i < threats->count; i++) {
        const threat *t = &threats->list[i];
        if (!t->bursts || t->distance > 1) {
            continue;
        }
        if (threats->awakeCount == 1 && healthPercent() >= 60) {
            // Get it over with while we can take it. escapeHazard() will get us out of the gas.
            ap.activity = "popping a bloat";
            return attackMonster(t->monst);
        }
    }
    return false;
}

static void findThreats(threatList *threats) {
    memset(threats, 0, sizeof(*threats));
    threats->closestAwake = threats->summoner = -1;
    threats->slowerThanUs = true;

    for (creatureIterator it = iterateCreatures(monsters); hasNextCreature(it) && threats->count < MAX_THREATS;) {
        creature *monst = nextCreature(&it);
        if (!isEnemyInView(monst)) {
            continue;
        }
        if (monst->info.flags & MONST_RESTRICTED_TO_LIQUID) {
            // Eels and the like can only be beaten by staying away from them.
            mem.waterIsDangerous = true;
            mem.lurkerSeenTurn = rogue.absoluteTurnNumber;
            if (healthPercent() < 80) {
                mem.recovering = true; // we'll want our strength to get past it
            }
            continue;
        }
        const threat t = assessThreat(monst);
        threats->list[threats->count] = t;
        if (t.awake) {
            threats->awakeCount++;
            if (t.distance <= 1) {
                threats->adjacentCount++;
            }
            if (threats->closestAwake == -1 || t.distance < threats->list[threats->closestAwake].distance) {
                threats->closestAwake = threats->count;
            }
            threats->anyRanged |= t.ranged;
            if (t.summoner && t.mobile
                && (threats->summoner == -1 || t.distance < threats->list[threats->summoner].distance)) {
                threats->summoner = threats->count;
            }
            if (monst->movementSpeed <= player.movementSpeed) {
                threats->slowerThanUs = false;
            }
        }
        threats->count++;
    }
    threats->danger = dangerOf(threats, false);
}

/* ---------------------------------- Items ---------------------------------- */

static boolean kindIsKnown(const item *theItem) {
    return (theItem->flags & ITEM_IDENTIFIED)
        || (tableForItemCategory(theItem->category) && tableForItemCategory(theItem->category)[theItem->kind].identified);
}

static boolean polarityIsKnown(const item *theItem, int polarity) {
    return itemMagicPolarity(theItem) == polarity
        && ((theItem->flags & ITEM_MAGIC_DETECTED)
            || (tableForItemCategory(theItem->category)
                && tableForItemCategory(theItem->category)[theItem->kind].magicPolarityRevealed)
            || ((theItem->category & (POTION | SCROLL)) && kindIsKnown(theItem)));
}

/// @brief Finds an item that we know the kind of.
static item *findKnown(unsigned short category, short kind) {
    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (theItem->category == category && theItem->kind == kind && kindIsKnown(theItem) && itemIsUsable(theItem)) {
            return theItem;
        }
    }
    return NULL;
}

static item *findReadyCharm(short kind) {
    item *theItem = findKnown(CHARM, kind);
    return (theItem && theItem->charges <= 0) ? theItem : NULL;
}

static item *findChargedStaff(short kind) {
    item *theItem = findKnown(STAFF, kind);
    return (theItem && theItem->charges > 0) ? theItem : NULL;
}

static boolean isThrownWeapon(const item *theItem) {
    return theItem->category == WEAPON
        && (theItem->kind == DART || theItem->kind == JAVELIN || theItem->kind == INCENDIARY_DART);
}

static fixpt knownEnchant(const item *theItem) {
    // Don't peek at the enchantment of unidentified items.
    return (theItem->flags & ITEM_IDENTIFIED) ? netEnchant(theItem) : strengthModifier(theItem);
}

/// @brief How good a weapon looks, given what the player knows about it.
static long weaponScore(const item *theItem) {
    long score = 50 * (theItem->damage.lowerBound + theItem->damage.upperBound);

    score = score * accuracyFraction(knownEnchant(theItem)) / FP_FACTOR;
    score = score * damageFraction(knownEnchant(theItem)) / FP_FACTOR;
    if (theItem->flags & ITEM_ATTACKS_STAGGER) {
        score = score * 55 / 100; // attacks take twice as long
    }
    if (theItem->flags & (ITEM_ATTACKS_ALL_ADJACENT | ITEM_ATTACKS_PENETRATE)) {
        score = score * 120 / 100;
    }
    if (style()->hunting == HUNT_SLEEPING && (theItem->flags & ITEM_SNEAK_ATTACK_BONUS)) {
        score = score * 250 / 100;
    }
    return score;
}

static long armorScore(const item *theItem) {
    return theItem->armor * 10L + 100 * knownEnchant(theItem) / FP_FACTOR;
}

static boolean manageEquipment(void) {
    item *bestWeapon = NULL, *bestArmor = NULL, *newRing = NULL;

    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if ((theItem->flags & ITEM_EQUIPPED)
            || !(theItem->category & (WEAPON | ARMOR | RING))
            || !itemIsUsable(theItem)
            || polarityIsKnown(theItem, MAGIC_POLARITY_MALEVOLENT)) {
            continue;
        }
        if (theItem->category == WEAPON && !isThrownWeapon(theItem)
            && (!bestWeapon || weaponScore(theItem) > weaponScore(bestWeapon))) {
            bestWeapon = theItem;
        } else if (theItem->category == ARMOR && (!bestArmor || armorScore(theItem) > armorScore(bestArmor))) {
            bestArmor = theItem;
        } else if (theItem->category == RING && !((theItem->flags & ITEM_IDENTIFIED) && theItem->enchant1 < 0)) {
            newRing = theItem;
        }
    }
    if (bestWeapon && (!rogue.weapon || weaponScore(bestWeapon) * 100 > weaponScore(rogue.weapon) * 115)
        && !(rogue.weapon && (rogue.weapon->flags & ITEM_CURSED))) {
        return equipBetterItem(bestWeapon);
    }
    if (bestArmor && (!rogue.armor || armorScore(bestArmor) > armorScore(rogue.armor) + 90)
        && !(rogue.armor && (rogue.armor->flags & ITEM_CURSED))) {
        return equipBetterItem(bestArmor);
    }
    if (newRing && (!rogue.ringLeft || !rogue.ringRight)) {
        return equipBetterItem(newRing);
    }
    return false;
}

static item *bestStaff(void) {
    item *best = NULL;
    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (theItem->category == STAFF && kindIsKnown(theItem)
            && (theItem->kind == STAFF_FIRE || theItem->kind == STAFF_LIGHTNING
                || theItem->kind == STAFF_POISON || theItem->kind == STAFF_CONJURATION)
            && (!best || theItem->enchant1 > best->enchant1)) {
            best = theItem;
        }
    }
    return best;
}

static item *chooseItemToEnchant(void) {
    const unsigned short preference = style()->enchants;
    item *weapon = rogue.weapon, *armor = rogue.armor;

    if ((preference & STAFF) && bestStaff()) {
        return bestStaff();
    }
    if ((preference & WEAPON) && (preference & ARMOR) && weapon && armor) {
        return weapon->timesEnchanted < armor->timesEnchanted ? weapon : armor;
    }
    if ((preference & WEAPON) && weapon) {
        return weapon;
    }
    return armor ? armor : weapon;
}

static item *chooseItemToIdentify(void) {
    const unsigned short order[] = {POTION, WAND, STAFF, RING, SCROLL, ARMOR, WEAPON, CHARM};
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        item *best = NULL;
        for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
            if (theItem->category == order[i] && (theItem->flags & ITEM_CAN_BE_IDENTIFIED)
                && (!best || theItem->quantity > best->quantity)) {
                best = theItem;
            }
        }
        if (best) {
            return best;
        }
    }
    return NULL;
}

/// @brief Answers promptForItemOfType() while the autopilot is running.
/// @return An item that meets the prompt's requirements, or NULL if there isn't one
item *autopilotChooseItem(unsigned short category, unsigned long requiredFlags, unsigned long forbiddenFlags) {
    item *choice = (requiredFlags & ITEM_CAN_BE_IDENTIFIED) ? chooseItemToIdentify() : chooseItemToEnchant();

    if (choice && (choice->category & category)
        && (choice->flags & requiredFlags) == requiredFlags && !(choice->flags & forbiddenFlags)) {
        return choice;
    }
    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if ((theItem->category & category)
            && (theItem->flags & requiredFlags) == requiredFlags && !(theItem->flags & forbiddenFlags)) {
            return theItem;
        }
    }
    return NULL;
}

/// @brief Answers chooseTarget() while the autopilot is running.
boolean autopilotChooseTarget(pos *target) {
    if (ap.hasTarget) {
        *target = ap.target;
    }
    return ap.hasTarget;
}

static boolean isOutOfFood(void) {
    return player.status[STATUS_NUTRITION] <= HUNGER_THRESHOLD
        && numberOfMatchingPackItems(FOOD, 0, 0, false) == 0;
}

static boolean eatIfHungry(void) {
    if (player.status[STATUS_NUTRITION] > HUNGER_THRESHOLD) {
        return false;
    }
    item *food = NULL;
    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (theItem->category == FOOD && itemIsUsable(theItem) && (!food || theItem->kind == FRUIT)) {
            food = theItem;
        }
    }
    if (!food) {
        return false;
    }
    ap.activity = "eating";
    return useItem(food);
}

static short missingStaffCharges(void) {
    short missing = 0;
    for (const item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (theItem->category == STAFF && kindIsKnown(theItem)) {
            missing += max(0, theItem->enchant1 - theItem->charges);
        }
    }
    return missing;
}

static boolean shouldTryUnknownItem(const item *theItem) {
    if (polarityIsKnown(theItem, MAGIC_POLARITY_MALEVOLENT)) {
        return false; // malevolent potions are for throwing
    }
    if (polarityIsKnown(theItem, MAGIC_POLARITY_BENEVOLENT) || style()->risk == RISK_HIGH) {
        return true;
    }
    if (healthPercent() < 90) {
        return false;
    }
    // Most scrolls are enchanting, so everyone reads them.
    return theItem->category == SCROLL || style()->risk == RISK_NORMAL || theItem->quantity >= 3;
}

/// @brief Reads and drinks things that are best used between fights.
/// @param besideStairs Whether we are about to leave the level. That makes it the best time to try
/// unknown potions, since we can get away from whatever comes out of the bottle.
static boolean manageItems(boolean besideStairs) {
    if (player.status[STATUS_CONFUSED] || player.status[STATUS_DARKNESS] || player.status[STATUS_LEVITATING]
        || player.status[STATUS_BURNING] || player.status[STATUS_NAUSEOUS]) {
        return false; // still dealing with the last one
    }
    const boolean safeSpot = !knownTerrainNearby(player.loc, 4, T_LAVA_INSTA_DEATH | T_IS_DEEP_WATER);

    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        boolean use = false;
        if (!(theItem->category & (SCROLL | POTION)) || !itemIsUsable(theItem)) {
            continue;
        }
        if (!kindIsKnown(theItem)) {
            use = safeSpot && shouldTryUnknownItem(theItem)
                && (theItem->category == SCROLL || style()->risk == RISK_HIGH || besideStairs);
        } else if (theItem->category == SCROLL) {
            switch (theItem->kind) {
                case SCROLL_ENCHANTING:
                    use = chooseItemToEnchant() != NULL;
                    break;
                case SCROLL_IDENTIFY:
                    use = numberOfMatchingPackItems(ALL_ITEMS, ITEM_CAN_BE_IDENTIFIED, 0, false) > 0;
                    break;
                case SCROLL_PROTECT_ARMOR:
                    use = rogue.armor && !(rogue.armor->flags & ITEM_PROTECTED);
                    break;
                case SCROLL_PROTECT_WEAPON:
                    use = rogue.weapon && !(rogue.weapon->flags & ITEM_PROTECTED);
                    break;
                case SCROLL_REMOVE_CURSE:
                    use = numberOfMatchingPackItems(ALL_ITEMS, ITEM_EQUIPPED | ITEM_CURSED, 0, false) > 0;
                    break;
                case SCROLL_RECHARGING:
                    use = missingStaffCharges() >= 2;
                    break;
                case SCROLL_MAGIC_MAPPING:
                    use = !(pmapAt(rogue.downLoc)->flags & (DISCOVERED | MAGIC_MAPPED));
                    break;
                default:
                    break;
            }
        } else {
            switch (theItem->kind) {
                case POTION_STRENGTH:
                case POTION_DETECT_MAGIC:
                case POTION_TELEPATHY:
                    use = true;
                    break;
                case POTION_LIFE:
                    use = theItem->quantity > 1;
                    break;
                case POTION_DESCENT:
                    use = style()->exploring == EXPLORE_DIVE && player.currentHP > gameConst->fallDamageMax && !hasAmulet() && rogue.depthLevel < gameConst->amuletLevel;
                    break;
                default:
                    break;
            }
        }
        if (use) {
            ap.activity = (theItem->category == SCROLL) ? "reading" : "drinking";
            return useItem(theItem);
        }
    }
    return false;
}

/* ---------------------------------- Combat ---------------------------------- */

static boolean fireIsSafe(pos target) {
    return distanceBetween(player.loc, target) >= 2
        && (player.status[STATUS_IMMUNE_TO_FIRE] > 5
            || (!knownTerrainNearby(player.loc, 1, T_IS_FLAMMABLE) && !knownTerrainNearby(target, 1, T_CAUSES_EXPLOSIVE_DAMAGE)));
}

/// @brief Uses the most suitable staff or wand on an enemy.
static boolean zapEnemies(const threatList *threats) {
    // What a summoner has in view is only the start of it.
    const int danger = threats->danger + (threats->summoner >= 0 ? 60 : 0);
    item *best = NULL;
    const threat *bestTarget = NULL;
    int bestScore = 0;

    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (!(theItem->category & (STAFF | WAND)) || !itemIsUsable(theItem) || theItem->charges <= 0) {
            continue;
        }
        const boolean known = kindIsKnown(theItem);
        for (short i = 0; i < threats->count; i++) {
            const threat *t = &threats->list[i];
            int score = 0;
            if ((!t->awake && style()->hunting != HUNT_EVERYTHING) || !canAutoTargetMonster(t->monst, theItem, AUTOTARGET_MODE_USE_STAFF_OR_WAND)) {
                continue;
            }
            if (!known) {
                if (theItem->category == STAFF) {
                    score = (danger >= style()->zapAboveDanger) ? 40 : 0;
                } else if (style()->risk == RISK_HIGH || danger >= 100) {
                    score = 30;
                }
            } else if (theItem->category == STAFF && danger >= style()->zapAboveDanger) {
                switch (theItem->kind) {
                    case STAFF_LIGHTNING:
                        score = 60;
                        break;
                    case STAFF_FIRE:
                        score = (fireIsSafe(t->monst->loc) && !t->monst->status[STATUS_BURNING]) ? 65 : 0;
                        break;
                    case STAFF_POISON:
                        score = t->monst->status[STATUS_POISONED] ? 0 : 55;
                        break;
                    case STAFF_CONJURATION:
                        score = 58;
                        break;
                    case STAFF_ENTRANCEMENT:
                        score = (danger >= 60 && !t->monst->status[STATUS_ENTRANCED]) ? 62 : 0;
                        break;
                    case STAFF_DISCORD:
                        score = (threats->awakeCount >= 2 && !t->monst->status[STATUS_DISCORDANT]) ? 57 : 0;
                        break;
                    case STAFF_OBSTRUCTION:
                        score = (danger >= 100 && t->distance >= 2) ? 45 : 0;
                        break;
                    default:
                        break;
                }
            } else if (theItem->category == WAND && danger >= 70) {
                switch (theItem->kind) {
                    case WAND_TELEPORT:
                        score = 70;
                        break;
                    case WAND_SLOW:
                        score = t->monst->status[STATUS_SLOWED] ? 0 : 50;
                        break;
                    case WAND_NEGATION:
                        score = 48;
                        break;
                    case WAND_POLYMORPH:
                        score = (danger >= 120) ? 46 : 0;
                        break;
                    case WAND_DOMINATION:
                        score = (wandDominate(t->monst) >= 40) ? 75 : 0;
                        break;
                    case WAND_BECKONING:
                        score = (t->ranged && t->distance >= 3) ? 44 : 0;
                        break;
                    default:
                        break;
                }
            }
            // Prefer whatever hurts the most.
            if (score) {
                score = score * 100 + (t->summoner ? 100 : min(99, t->damagePerTurn / 20));
            }
            if (score > bestScore) {
                bestScore = score;
                best = theItem;
                bestTarget = t;
            }
        }
    }
    if (!best) {
        return false;
    }
    ap.activity = "zapping";
    return zapAt(best, bestTarget->monst->loc);
}

static boolean throwAtEnemies(const threatList *threats) {
    item *best = NULL;
    const threat *bestTarget = NULL;
    int bestScore = 0;

    for (item *theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        const boolean weapon = isThrownWeapon(theItem);
        if (!itemIsUsable(theItem)
            || (theItem->flags & ITEM_EQUIPPED)
            || !(weapon || (theItem->category == POTION && polarityIsKnown(theItem, MAGIC_POLARITY_MALEVOLENT)))) {
            continue;
        }
        for (short i = 0; i < threats->count; i++) {
            const threat *t = &threats->list[i];
            int score = 0;
            if ((!t->awake && !(style()->throwAboveDanger == 0))
                || (t->distance < 2 && !(weapon && t->corrosive && theItem->kind != INCENDIARY_DART)) || t->distance > 10
                || !canAutoTargetMonster(t->monst, theItem, AUTOTARGET_MODE_THROW)) {
                continue;
            }
            // Harmless floaters burst when they die, so pop them from afar.
            const boolean pop = weapon && t->bursts && t->distance >= 3;
            if (weapon) {
                if ((t->bursts || (threats->danger < style()->throwAboveDanger && !t->summoner && !t->corrosive)) && !pop) {
                    continue;
                }
                if (theItem->kind == INCENDIARY_DART) {
                    score = (threats->danger >= 50 && fireIsSafe(t->monst->loc) && !t->monst->status[STATUS_BURNING]) ? 60 : 0;
                } else {
                    score = (theItem->kind == JAVELIN) ? 50 : 40;
                }
            } else if (threats->danger >= 60 && t->distance >= 4) {
                if (!kindIsKnown(theItem)) {
                    score = 45;
                } else {
                    switch (theItem->kind) {
                        case POTION_INCINERATION:
                            score = fireIsSafe(t->monst->loc) ? 80 : 0;
                            break;
                        case POTION_CONFUSION:
                        case POTION_PARALYSIS:
                        case POTION_POISON:
                            score = 70;
                            break;
                        default:
                            break;
                    }
                }
            }
            if (score) {
                score = score * 100 + (t->summoner ? 40 : 20) - t->distance;
            }
            if (score > bestScore) {
                bestScore = score;
                best = theItem;
                bestTarget = t;
            }
        }
    }
    if (!best) {
        return false;
    }
    ap.activity = "throwing";
    return throwAt(best, bestTarget->monst->loc);
}

/// @brief Blinks to wherever is farthest from the enemy.
static boolean blinkAway(const threatList *threats) {
    item *staff = findChargedStaff(STAFF_BLINKING);
    pos bestTarget = INVALID_POS;
    short bestDistance = 3;

    if (!staff || threats->closestAwake == -1) {
        return false;
    }
    const short range = staffBlinkDistance(netEnchant(staff));
    for (enum directions dir = 0; dir < DIRECTION_COUNT; dir++) {
        pos loc = player.loc;
        for (short i = 0; i < range; i++) {
            const pos next = posNeighborInDirection(loc, dir);
            if (!isPosInMap(next) || !(pmapAt(next)->flags & DISCOVERED)
                || knownTerrain(next, T_OBSTRUCTS_PASSABILITY) || monsterAtLoc(next)) {
                break;
            }
            loc = next;
        }
        const short distance = distanceBetween(loc, threats->list[threats->closestAwake].monst->loc);
        if (distance > bestDistance && !knownTerrainNearby(loc, 1, terrainWeFear())) {
            bestDistance = distance;
            bestTarget = loc;
        }
    }
    return isPosInMap(bestTarget) && zapAt(staff, bestTarget);
}

/// @brief Last resorts, for when we are losing.
static boolean useEmergencyItems(const threatList *threats) {
    item *theItem;
    const boolean dying = healthPercent() < 25
        || player.status[STATUS_POISONED] * player.poisonAmount >= player.currentHP;

    ap.activity = "in trouble";
    if (dying || healthPercent() < 40) {
        if ((theItem = findReadyCharm(CHARM_HEALTH))) {
            return useItem(theItem);
        }
    }
    if (dying && (theItem = findKnown(POTION, POTION_LIFE))) {
        return useItem(theItem);
    }
    if (threats->awakeCount == 0) {
        return false;
    }
    if ((theItem = findReadyCharm(CHARM_PROTECTION))
        || (theItem = findReadyCharm(CHARM_GUARDIAN))) {
        return useItem(theItem);
    }
    if (!player.status[STATUS_HASTED]
        && ((theItem = findReadyCharm(CHARM_HASTE)) || (theItem = findKnown(POTION, POTION_HASTE_SELF)))) {
        return useItem(theItem);
    }
    if ((theItem = findReadyCharm(CHARM_TELEPORTATION)) || (theItem = findKnown(SCROLL, SCROLL_TELEPORT))) {
        return useItem(theItem);
    }
    if (blinkAway(threats)) {
        return true;
    }
    if (threats->adjacentCount > 0 && !cellHasTerrainFlag(player.loc, T_SACRED)
        && (theItem = findKnown(SCROLL, SCROLL_SANCTUARY))) {
        return useItem(theItem);
    }
    if (threats->awakeCount >= 2
        && ((theItem = findKnown(SCROLL, SCROLL_NEGATION)) || (theItem = findKnown(SCROLL, SCROLL_DISCORD)))) {
        return useItem(theItem);
    }
    if (!hasAmulet() && rogue.depthLevel < gameConst->amuletLevel && !player.status[STATUS_LEVITATING]
        && player.currentHP > gameConst->fallDamageMin
        && (theItem = findKnown(POTION, POTION_DESCENT))) {
        return useItem(theItem);
    }
    if (dying) {
        // An unknown scroll might be teleportation, and with nothing left to lose, any potion might help.
        for (theItem = packItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
            if ((theItem->category & (SCROLL | POTION)) && !kindIsKnown(theItem) && itemIsUsable(theItem)
                && !polarityIsKnown(theItem, MAGIC_POLARITY_MALEVOLENT)) {
                return useItem(theItem);
            }
        }
    }
    return false;
}

/// @brief Takes a step away from everything dangerous, toward the stairs if we can get there first.
static boolean retreat(const threatList *threats) {
    pos origins[MAX_THREATS];
    short count = 0;
    boolean moved = false;

    if (mem.retreatSteps >= MAX_RETREAT_STEPS || (player.bookkeepingFlags & MB_SEIZED) || player.status[STATUS_STUCK]) {
        return false;
    }
    for (short i = 0; i < threats->count; i++) {
        if (threats->list[i].awake) {
            origins[count++] = threats->list[i].monst->loc;
        }
    }
    if (count == 0) {
        return false;
    }

    short **enemyDistance = allocGrid(), **ourDistance = allocGrid();
    distancesFrom(enemyDistance, origins, count);
    distancesFrom(ourDistance, &player.loc, 1);

    const pos exit = hasAmulet() ? rogue.upLoc : rogue.downLoc;
    const pos doorstep = exit;
    if ((pmapAt(exit)->flags & (DISCOVERED | MAGIC_MAPPED))
        && (hasAmulet() || rogue.depthLevel < gameConst->amuletLevel)) {
        // The staircase itself is in the wall, so measure to the space in front of it.
        short us = UNREACHABLE, them = UNREACHABLE;
        for (enum directions dir = 0; dir < 4; dir++) {
            const pos loc = posNeighborInDirection(doorstep, dir);
            if (isPosInMap(loc)) {
                us = min(us, ourDistance[loc.x][loc.y]);
                them = min(them, enemyDistance[loc.x][loc.y]);
            }
        }
        if (us < them && us < 40) {
            moved = stepToward(exit, 0);
        }
    }

    // Standing still is better than running from something as fast as we are when it is already adjacent.
    const short here = enemyDistance[player.loc.x][player.loc.y];
    if (!moved && here < UNREACHABLE && (here > 1 || threats->slowerThanUs)) {
        short **map = allocGrid();
        for (short x = 0; x < DCOLS; x++) {
            for (short y = 0; y < DROWS; y++) {
                map[x][y] = (enemyDistance[x][y] >= UNREACHABLE) ? UNREACHABLE : enemyDistance[x][y] * -13;
            }
        }
        const enum directions dir = directionToGoals(map, 0);
        freeGrid(map);
        if (dir != NO_DIRECTION) {
            const pos loc = posNeighborInDirection(player.loc, dir);
            if (enemyDistance[loc.x][loc.y] >= here) {
                moved = step(dir, 0);
            }
        }
    }
    freeGrid(enemyDistance);
    freeGrid(ourDistance);

    if (moved) {
        mem.retreatSteps++;
        mem.retreats++;
    }
    return moved;
}

static boolean attackAdjacent(const threatList *threats, boolean includeSleeping) {
    const threat *best = NULL;
    for (short i = 0; i < threats->count; i++) {
        const threat *t = &threats->list[i];
        if (t->distance > 1 || t->bursts
            || (!t->awake && !includeSleeping)
            || (diagonalBlocked(player.loc.x, player.loc.y, t->monst->loc.x, t->monst->loc.y, false)
                && !(t->monst->info.flags & MONST_ATTACKABLE_THRU_WALLS))) {
            continue;
        }
        if (!best || t->turnsToKill < best->turnsToKill) {
            best = t;
        }
    }
    if (!best) {
        return false;
    }
    ap.activity = "fighting";
    return attackMonster(best->monst);
}

static boolean approach(const threatList *threats) {
    const enum huntStyles hunting = style()->hunting;
    if (rogue.absoluteTurnNumber < mem.noChaseUntil) {
        return false;
    }
    if (++mem.chaseTurns > MAX_CHASE_TURNS) {
        // It's probably somewhere that we can't get to.
        mem.chaseTurns = 0;
        mem.noChaseUntil = rogue.absoluteTurnNumber + 300;
        return false;
    }
    short **map = allocGrid();
    boolean anyone = false;

    fillGrid(map, UNREACHABLE);
    for (short i = 0; i < threats->count; i++) {
        const threat *t = &threats->list[i];
        const boolean fleeing = (t->monst->creatureState == MONSTER_FLEEING);
        boolean go;
        if (!t->mobile || t->bursts || (fleeing && t->monst->movementSpeed <= player.movementSpeed)) {
            go = false; // can't be reached or caught
        } else if (t->awake) {
            // Everyone charges archers and spellcasters, since waiting for them doesn't help.
            go = (hunting != HUNT_NOTHING) || t->ranged;
        } else {
            go = (hunting == HUNT_EVERYTHING || hunting == HUNT_SLEEPING);
        }
        if (go) {
            map[t->monst->loc.x][t->monst->loc.y] = 0;
            anyone = true;
        }
    }
    const enum directions dir = anyone ? directionToGoals(map, 0) : NO_DIRECTION;
    freeGrid(map);
    if (dir == NO_DIRECTION) {
        return false;
    }
    ap.activity = threats->awakeCount ? "attacking" : "stalking";
    return step(dir, 0);
}

/// @brief How many sides a location can be attacked from.
static short openSides(pos loc) {
    short count = 0;
    for (enum directions dir = 0; dir < DIRECTION_COUNT; dir++) {
        const pos next = posNeighborInDirection(loc, dir);
        if (isPosInMap(next) && !knownTerrain(next, T_OBSTRUCTS_PASSABILITY)
            && !diagonalBlocked(loc.x, loc.y, next.x, next.y, true)) {
            count++;
        }
    }
    return count;
}

/// @brief Meets groups of enemies in a corridor or doorway, where they can't surround us.
static boolean takePosition(const threatList *threats) {
    const short here = openSides(player.loc);
    boolean group = threats->awakeCount >= 2;

    for (short i = 0; i < threats->count; i++) {
        if (threats->list[i].awake && (threats->list[i].monst->info.abilityFlags & MA_CLONE_SELF_ON_DEFEND)) {
            group = true;
        }
    }
    if (!group || threats->anyRanged || threats->adjacentCount > 0 || threats->danger < 15
        || style()->hunting == HUNT_EVERYTHING || mem.stalemateTurns >= 10 || mem.losingHealth) {
        return false;
    }
    ap.activity = "taking position";
    if (here <= 2) {
        return restOneTurn(); // let them come to us
    }

    pos origins[MAX_THREATS], best = INVALID_POS;
    short count = 0, bestScore = here * 3 - 4;
    for (short i = 0; i < threats->count; i++) {
        if (threats->list[i].awake) {
            origins[count++] = threats->list[i].monst->loc;
        }
    }
    short **enemyDistance = allocGrid(), **ourDistance = allocGrid();
    distancesFrom(enemyDistance, origins, count);
    distancesFrom(ourDistance, &player.loc, 1);
    for (short x = max(1, player.loc.x - 7); x <= min(DCOLS - 2, player.loc.x + 7); x++) {
        for (short y = max(1, player.loc.y - 7); y <= min(DROWS - 2, player.loc.y + 7); y++) {
            const pos loc = {x, y};
            if (ourDistance[x][y] > 7 || ourDistance[x][y] + 1 >= enemyDistance[x][y] || knownTerrain(loc, terrainWeFear())
                || (pmapAt(loc)->flags & HAS_STAIRS)) {
                continue;
            }
            const short score = openSides(loc) * 3 + ourDistance[x][y];
            if (score < bestScore) {
                bestScore = score;
                best = loc;
            }
        }
    }
    freeGrid(enemyDistance);
    freeGrid(ourDistance);
    return isPosInMap(best) && stepToward(best, 0);
}

static boolean fight(const threatList *threats) {
    const autopilotStyle *s = style();
    const threat *closest = (threats->closestAwake >= 0) ? &threats->list[threats->closestAwake] : NULL;

    if (closest) {
        const boolean losing = threats->danger > 0
            && (healthPercent() < s->fleeBelowHealth || threats->danger > s->fleeAboveDanger);
        const boolean desperate = threats->danger >= 100
            || (healthPercent() < 25 && threats->danger >= 25);

        if (desperate && useEmergencyItems(threats)) {
            return true;
        }
        if (zapEnemies(threats) || throwAtEnemies(threats)) {
            return true;
        }
        if (losing) {
            ap.activity = "retreating";
            if (retreat(threats)) {
                return true;
            }
        }
        if (s->keepsDistance && threats->slowerThanUs && closest->distance <= 2) {
            ap.activity = "keeping distance";
            if (retreat(threats)) {
                return true;
            }
        }
        if (threats->summoner >= 0 && threats->list[threats->summoner].distance <= 8) {
            // There will always be more minions, so go for whoever is making them.
            ap.activity = "charging the summoner";
            if (threats->list[threats->summoner].distance == 1 && attackMonster(threats->list[threats->summoner].monst)) {
                return true;
            }
            if (mem.stalemateTurns < 8 && stepToward(threats->list[threats->summoner].monst->loc, 0)) {
                return true;
            }
        }
        if (handleBloats(threats)) {
            return true;
        }
        if (takePosition(threats)) {
            return true;
        }
        if (attackAdjacent(threats, s->hunting == HUNT_EVERYTHING)) {
            return true;
        }
        if (closest->bursts && threats->awakeCount == 1) {
            return false; // it's slow and harmless, so get on with things
        }
        // Let an approaching enemy take the last step, so that we strike first.
        if (s->hunting != HUNT_EVERYTHING
            && closest->distance == 2 && closest->mobile && !closest->ranged
            && closest->monst->creatureState == MONSTER_TRACKING_SCENT
            && mem.stalemateTurns < 3 && !mem.losingHealth) {
            ap.activity = "waiting";
            return restOneTurn();
        }
        if (approach(threats)) {
            return true;
        }
        if (closest->monst->creatureState == MONSTER_TRACKING_SCENT && closest->mobile && mem.stalemateTurns < 8 && !mem.losingHealth) {
            ap.activity = "waiting";
            return restOneTurn();
        }
        return false;
    }

    // Everything in view is asleep.
    if ((s->hunting == HUNT_EVERYTHING || s->hunting == HUNT_SLEEPING)
        && healthPercent() >= s->restBelow
        && dangerOf(threats, true) <= s->fleeAboveDanger) {

        if (s->throwAboveDanger == 0 && throwAtEnemies(threats)) {
            return true;
        }
        return attackAdjacent(threats, true) || approach(threats);
    }
    return false;
}

/* ---------------------------------- Everything else ---------------------------------- */

/// @brief Gets out of fire, gas and the like.
static boolean escapeHazard(void) {
    const unsigned long fears = terrainWeFear() & (T_HARMFUL_TERRAIN | (mem.takingDrasticAction ? 0 : T_IS_DEEP_WATER));
    const boolean burning = player.status[STATUS_BURNING] && player.status[STATUS_IMMUNE_TO_FIRE] <= 0;

    if (!burning && !cellHasTerrainFlag(player.loc, fears)) {
        return false;
    }
    ap.activity = "escaping";

    short **map = allocGrid(), **hazardDistance = allocGrid();
    pos hazards[DCOLS * DROWS];
    short count = 0;
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            if (knownTerrain((pos) {x, y}, fears & T_HARMFUL_TERRAIN)) {
                hazards[count++] = (pos) {x, y};
            }
        }
    }
    distancesFrom(hazardDistance, hazards, count);
    fillGrid(map, UNREACHABLE);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            const pos loc = {x, y};
            if (!(pmapAt(loc)->flags & DISCOVERED) || posEq(loc, player.loc) || (pmapAt(loc)->flags & HAS_MONSTER)
                || knownTerrain(loc, T_OBSTRUCTS_PASSABILITY | T_LAVA_INSTA_DEATH | T_AUTO_DESCENT | T_IS_DF_TRAP | fears)) {
                continue;
            }
            if (burning && cellHasTMFlag(loc, TM_EXTINGUISHES_FIRE)) {
                map[x][y] = 0;
            } else if (!knownTerrain(loc, T_IS_DEEP_WATER | T_SPONTANEOUSLY_IGNITES)) {
                map[x][y] = 60;
                if (burning && knownTerrain(loc, T_IS_FLAMMABLE)) {
                    map[x][y] += 140;
                }
                // Gas and fire spread, so get well away from them.
                map[x][y] += 12 * max(0, 8 - hazardDistance[x][y]);
            }
        }
    }
    if (!hasAmulet() && rogue.depthLevel < gameConst->amuletLevel
        && rogue.absoluteTurnNumber > mem.arrivalTurn + 10
        && (pmapAt(rogue.downLoc)->flags & (DISCOVERED | MAGIC_MAPPED))) {
        map[rogue.downLoc.x][rogue.downLoc.y] = 0;
    }
    const enum directions dir = directionToGoals(map, fears);
    freeGrid(map);
    freeGrid(hazardDistance);
    return step(dir, fears | (burning ? T_IS_DEEP_WATER : 0));
}

/// @brief Gets out of reach of whatever just surfaced nearby.
static boolean leaveShore(void) {
    if (!mem.waterIsDangerous
        || (rogue.absoluteTurnNumber > mem.lurkerSeenTurn + 5 && !mem.recovering)
        || !knownTerrainNearby(player.loc, 1, T_IS_DEEP_WATER)) {
        return false;
    }
    ap.activity = "avoiding the water";
    short **map = allocGrid();
    fillGrid(map, UNREACHABLE);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            const pos loc = {x, y};
            if ((pmapAt(loc)->flags & DISCOVERED) && !knownTerrain(loc, T_OBSTRUCTS_PASSABILITY | terrainWeFear())
                && !knownTerrainNearby(loc, 1, T_IS_DEEP_WATER)) {
                map[x][y] = 0;
            }
        }
    }
    const enum directions dir = directionToGoals(map, 0);
    freeGrid(map);
    return step(dir, 0);
}

static boolean shouldRest(const threatList *threats) {
    const autopilotStyle *s = style();
    const boolean hungry = isOutOfFood();
    const boolean ailing = player.status[STATUS_CONFUSED] || player.status[STATUS_HALLUCINATING] > 100
        || player.status[STATUS_DARKNESS] > 50 || player.status[STATUS_NAUSEOUS] || player.status[STATUS_WEAKENED] > 100
        || player.status[STATUS_POISONED];

    if (threats->awakeCount > 0 || hungry || rogue.absoluteTurnNumber < mem.noRestUntil) {
        return false;
    }
    if (mem.restTurns > 0 && player.currentHP < mem.lastHealth && !player.status[STATUS_POISONED]) {
        // Something we can't see is hurting us, so this is a bad place to rest.
        mem.noRestUntil = rogue.absoluteTurnNumber + 20;
        return false;
    }
    if (mem.restTurns > MAX_REST_TURNS) {
        mem.noRestUntil = rogue.absoluteTurnNumber + 300;
        return false;
    }
    if (healthPercent() < s->restBelow) {
        mem.recovering = true;
    } else if (healthPercent() >= max(80, s->restUntil) || (!mem.waterIsDangerous && healthPercent() >= s->restUntil)) {
        mem.recovering = false;
    }
    if (mem.recovering || (ailing && s->exploring != EXPLORE_DIVE)) {
        return true;
    }
    if (s->waitsForCharges) {
        const item *staff = bestStaff();
        return staff && staff->charges * 2 < staff->enchant1;
    }
    return false;
}

static long measureProgress(void) {
    long discovered = 0;
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            if (pmap[x][y].flags & DISCOVERED) {
                discovered++;
            }
        }
    }
    return discovered + 10000L * rogue.depthLevel + 31 * numberOfItemsInPack() + rogue.gold;
}

/// @brief Goes somewhere new to look for secret doors.
static boolean searchForSecrets(void) {
    ap.activity = "searching";
    if (isPosInMap(mem.searchSpot) && !posEq(player.loc, mem.searchSpot)) {
        if (stepToward(mem.searchSpot, 0)) {
            return true;
        }
        mem.searchSpot = INVALID_POS;
    }
    if (isPosInMap(mem.searchSpot) && mem.searchTurns < 5) {
        mem.searchTurns++;
        manualSearch();
        return true;
    }
    mem.searchSpot = INVALID_POS;
    if (mem.searchSpots >= SEARCH_SPOTS) {
        return false;
    }

    // Pick a reachable spot. Dead ends are the most promising.
    short **distance = allocGrid();
    short bestScore = -1;
    distancesFrom(distance, &player.loc, 1);
    for (short x = 1; x < DCOLS - 1; x++) {
        for (short y = 1; y < DROWS - 1; y++) {
            if (distance[x][y] >= UNREACHABLE || (pmap[x][y].flags & (HAS_MONSTER | HAS_STAIRS))) {
                continue;
            }
            short walls = 0;
            boolean searchedNearby = false;
            for (short i = 0; i < mem.searchSpots; i++) {
                searchedNearby |= distanceBetween((pos) {x, y}, mem.searchedSpots[i]) < 6;
            }
            for (enum directions dir = 0; dir < 4; dir++) {
                if (knownTerrain(posNeighborInDirection((pos) {x, y}, dir), T_OBSTRUCTS_PASSABILITY)) {
                    walls++;
                }
            }
            // A cheap hash spreads out the spots without using the game's RNG.
            const short score = (searchedNearby ? 0 : 300) + (walls >= 3 ? 100 : 0) + (x * 37 + y * 91 + mem.searchSpots * 53) % 120;
            if (score > bestScore) {
                bestScore = score;
                mem.searchSpot = (pos) {x, y};
            }
        }
    }
    freeGrid(distance);
    mem.searchedSpots[mem.searchSpots++] = mem.searchSpot;
    mem.searchTurns = 0;
    return bestScore >= 0 && (posEq(mem.searchSpot, player.loc) || stepToward(mem.searchSpot, 0));
}

static boolean isEnemyNearby(void) {
    for (creatureIterator it = iterateCreatures(monsters); hasNextCreature(it);) {
        const creature *monst = nextCreature(&it);
        if (isEnemyInView(monst) && monst->creatureState != MONSTER_SLEEPING) {
            return true;
        }
    }
    return false;
}

/// @brief Whether a location is known, and next to somewhere that isn't.
static boolean isFrontier(pos loc) {
    if (!(pmapAt(loc)->flags & DISCOVERED) || knownTerrain(loc, T_OBSTRUCTS_PASSABILITY)) {
        return false;
    }
    for (enum directions dir = 0; dir < 4; dir++) {
        const pos next = posNeighborInDirection(loc, dir);
        if (isPosInMap(next) && !(pmapAt(next)->flags & DISCOVERED)) {
            return true;
        }
    }
    return false;
}

/// @brief Heads for the next level by the stairs or by jumping into a pit, whichever is closer.
static boolean leaveLevel(unsigned long allowed) {
    const boolean goingUp = hasAmulet();
    const pos stairs = goingUp ? rogue.upLoc : rogue.downLoc;
    if (distanceBetween(player.loc, stairs) <= 1 && !isEnemyNearby()) {
        if (manageItems(true)) {
            return true;
        }
        if (style()->restBelow > 50 && healthPercent() < style()->restUntil && !isOutOfFood()
            && !player.status[STATUS_POISONED] && !cellHasTerrainFlag(player.loc, terrainWeFear())
            && rogue.absoluteTurnNumber >= mem.noRestUntil) {
            mem.recovering = true; // get ready for the next level
            ap.activity = "resting";
            ap.resting = true;
            mem.rests++;
            mem.lastProgressTurn++;
            return restOneTurn();
        }
    }
    const boolean canJump = !goingUp && player.currentHP > gameConst->fallDamageMax && !player.status[STATUS_LEVITATING]
        && rogue.depthLevel < gameConst->amuletLevel;
    boolean found = false;

    short **map = allocGrid();
    fillGrid(map, UNREACHABLE);
    if (pmapAt(stairs)->flags & (DISCOVERED | MAGIC_MAPPED)) {
        map[stairs.x][stairs.y] = 0;
        found = true;
    }
    for (short x = 0; canJump && x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            if (knownTerrain((pos) {x, y}, T_AUTO_DESCENT) && !knownTerrain((pos) {x, y}, T_OBSTRUCTS_PASSABILITY | T_LAVA_INSTA_DEATH)) {
                map[x][y] = 5;
                found = true;
            }
        }
    }
    const enum directions dir = found ? directionToGoals(map, allowed | T_AUTO_DESCENT) : NO_DIRECTION;
    freeGrid(map);
    return step(dir, allowed | (canJump ? T_AUTO_DESCENT : 0));
}

/// @brief Marks everywhere worth going to that exploring can't reach.
static void markUnreachedGoals(short **map, unsigned long allowed) {
    fillGrid(map, UNREACHABLE);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            const pos loc = {x, y};
            if (!posEq(loc, player.loc) && isFrontier(loc) && !knownTerrain(loc, terrainWeFear() & ~allowed)) {
                map[x][y] = 0;
            }
        }
    }
}

/// @brief Goes to see whether gas that we remember has cleared, and waits if it hasn't.
static boolean waitForGas(void) {
    const unsigned long gas = terrainWeFear() & T_HARMFUL_TERRAIN & ~T_CAUSES_POISON; // lichen never clears
    const pos stairs = hasAmulet() ? rogue.upLoc : rogue.downLoc;
    boolean anyGas = false;

    if (mem.gasTurns >= MAX_GAS_TURNS) {
        return false;
    }
    short **map = allocGrid();
    markUnreachedGoals(map, gas);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            anyGas |= knownTerrain((pos) {x, y}, gas);
        }
    }
    if (pmapAt(stairs)->flags & (DISCOVERED | MAGIC_MAPPED)) {
        map[stairs.x][stairs.y] = 0;
    }
    const enum directions dir = anyGas ? directionToGoals(map, gas) : NO_DIRECTION;
    freeGrid(map);
    if (dir == NO_DIRECTION) {
        return false;
    }
    ap.activity = "waiting for the gas to clear";
    mem.gasTurns++;
    return step(dir, 0) || restOneTurn();
}

/// @brief Walks through lichen, if there is little enough of it to survive the poison.
static boolean crossLichen(void) {
    const short lichenCost = 1000;
    const pos stairs = hasAmulet() ? rogue.upLoc : rogue.downLoc;
    short **map = allocGrid(), **costMap = allocGrid();

    markUnreachedGoals(map, 0);
    if (pmapAt(stairs)->flags & (DISCOVERED | MAGIC_MAPPED)) {
        map[stairs.x][stairs.y] = 0;
    }
    populateCreatureCostMap(costMap, &player);
    for (short x = 0; x < DCOLS; x++) {
        for (short y = 0; y < DROWS; y++) {
            const pos loc = {x, y};
            if (costMap[x][y] == PDS_FORBIDDEN && knownTerrain(loc, T_CAUSES_POISON)
                && !knownTerrain(loc, (terrainWeFear() & ~T_CAUSES_POISON) | T_OBSTRUCTS_PASSABILITY)) {
                costMap[x][y] = lichenCost;
            } else if (costMap[x][y] > 0) {
                costMap[x][y] = 1;
            }
        }
    }
    dijkstraScan(map, costMap, true);
    // Each patch does about 10 points of damage.
    const short patches = (map[player.loc.x][player.loc.y] + lichenCost - 1) / lichenCost;
    const short poison = player.status[STATUS_POISONED] * player.poisonAmount;
    const enum directions dir = (map[player.loc.x][player.loc.y] < UNREACHABLE && patches * 11 + poison < player.currentHP)
        ? nextStep(map, player.loc, NULL, false) : NO_DIRECTION;
    freeGrid(costMap);
    freeGrid(map);
    return step(dir, T_CAUSES_POISON);
}

/// @brief Uses magic to get past an obstacle, or swims. Swimming can wash items away.
static boolean takeDrasticAction(void) {
    const unsigned long allowed = T_IS_DEEP_WATER;
    const unsigned long gas = terrainWeFear() & T_HARMFUL_TERRAIN & ~T_CAUSES_POISON; // lichen never clears
    const pos stairs = hasAmulet() ? rogue.upLoc : rogue.downLoc;
    item *theItem;

    ap.activity = "looking for a way through";
    if (!hasAmulet() && rogue.depthLevel < gameConst->amuletLevel && player.currentHP > gameConst->fallDamageMax
        && (theItem = findKnown(POTION, POTION_DESCENT))) {
        return useItem(theItem);
    }
    if (leaveLevel(allowed)) {
        return true;
    }
    short **map = allocGrid();
    markUnreachedGoals(map, allowed | gas);
    if (pmapAt(stairs)->flags & (DISCOVERED | MAGIC_MAPPED)) {
        map[stairs.x][stairs.y] = 0;
    }
    const enum directions dir = directionToGoals(map, allowed | gas);
    freeGrid(map);
    if (step(dir, allowed)) {
        return true;
    }
    if (crossLichen()) {
        return true;
    }
    if (dir != NO_DIRECTION && mem.gasTurns < 2 * MAX_GAS_TURNS) {
        mem.gasTurns++;
        return restOneTurn();
    }
    if ((theItem = findReadyCharm(CHARM_TELEPORTATION)) || (theItem = findKnown(SCROLL, SCROLL_TELEPORT))) {
        return useItem(theItem);
    }
    // We may only be remembering the gas, and the alternative is giving up.
    return step(dir, allowed | gas);
}

static boolean fetchAmulet(void) {
    if (hasAmulet()) {
        return false;
    }
    for (const item *theItem = floorItems->nextItem; theItem != NULL; theItem = theItem->nextItem) {
        if (theItem->category == AMULET && (pmapAt(theItem->loc)->flags & DISCOVERED)) {
            ap.activity = "taking the Amulet";
            return stepToward(theItem->loc, 0);
        }
    }
    return false;
}

static boolean travelOn(void) {
    const autopilotStyle *s = style();
    const boolean goingUp = hasAmulet();
    const pos stairs = goingUp ? rogue.upLoc : rogue.downLoc;
    const boolean stairsKnown = (pmapAt(stairs)->flags & (DISCOVERED | MAGIC_MAPPED)) != 0;
    const boolean amuletIsHere = !goingUp && rogue.depthLevel == gameConst->amuletLevel;
    const boolean stuck = mem.exploreSteps > STUCK_STEPS;

    if (amuletIsHere && fetchAmulet()) {
        return true;
    }
    if (stairsKnown && !amuletIsHere && (goingUp || s->exploring == EXPLORE_DIVE)) {
        ap.activity = goingUp ? "escaping with the Amulet" : "heading for the stairs";
        if (leaveLevel(0)) {
            return true;
        }
    }
    if (mem.takingDrasticAction && takeDrasticAction()) {
        return true; // see it through instead of dithering
    }
    if (!stuck) {
        ap.activity = "exploring";
        if (exploreOneStep()) {
            mem.finishedExploring = false;
            mem.exploreSteps++;
            return true;
        }
        if (rogue.gameHasEnded) {
            return true;
        }
    }
    if (!mem.finishedExploring) {
        mem.finishedExploring = true;
        mem.searchTurns = 0;
    }
    if (s->exploring == EXPLORE_THOROUGH && !isOutOfFood() && !goingUp && !stuck && mem.searchSpots < 3 && searchForSecrets()) {
        return true;
    }
    if (stairsKnown && !amuletIsHere) {
        ap.activity = "heading for the stairs";
        if (leaveLevel(0)) {
            return true;
        }
    }
    if (!stairsKnown && !amuletIsHere && !goingUp && leaveLevel(0)) {
        return true;
    }
    if (waitForGas()) {
        return true;
    }
    if (searchForSecrets()) {
        return true;
    }
    if (amuletIsHere && stairsKnown && rogue.depthLevel < gameConst->deepestLevel && stepToward(stairs, 0)) {
        return true;
    }
    mem.takingDrasticAction = takeDrasticAction();
    return mem.takingDrasticAction;
}

static void updateMemory(const threatList *threats) {
    if (mem.seed != rogue.seed || mem.depth == 0 || rogue.absoluteTurnNumber < mem.lastTurn) {
        // It's a different game.
        memset(&mem, 0, sizeof(mem));
        mem.seed = rogue.seed;
    }
    mem.decisionsThisTurn = (mem.lastTurn == rogue.absoluteTurnNumber) ? mem.decisionsThisTurn + 1 : 0;
    mem.lastTurn = rogue.absoluteTurnNumber;
    if (mem.depth != rogue.depthLevel) {
        mem.depth = rogue.depthLevel;
        mem.arrivalTurn = rogue.absoluteTurnNumber;
        mem.finishedExploring = false;
        mem.searchTurns = mem.searchSpots = mem.gasTurns = mem.exploreSteps = mem.chaseTurns = 0;
        mem.takingDrasticAction = mem.waterIsDangerous = false;
        mem.searchSpot = INVALID_POS;
        mem.noRestUntil = mem.ignoreThreatsUntil = 0;
        mem.retreatSteps = mem.stalemates = 0;
    }
    const long progress = measureProgress();
    if (progress != mem.progress) {
        mem.progress = progress;
        mem.exploreSteps = 0;
        mem.takingDrasticAction = false; // there may be a better way now
        mem.lastProgressTurn = rogue.absoluteTurnNumber;
    }

    mem.losingHealth = player.currentHP < mem.healthLastTurn;
    mem.healthLastTurn = player.currentHP;

    // Notice fights that are going nowhere.
    long threatHealth = 0;
    for (short i = 0; i < threats->count; i++) {
        threatHealth += threats->list[i].monst->currentHP;
    }
    if (threats->awakeCount == 0) {
        // They may only be out of sight, so don't start afresh right away.
        if (rogue.absoluteTurnNumber > mem.lastThreatTurn + 20) {
            mem.stalemateTurns = 0;
            mem.retreatSteps = 0;
        }
    } else if (threatHealth != mem.lastThreatHealth) {
        mem.stalemateTurns = 0;
    } else if (++mem.stalemateTurns > STALEMATE_TURNS) {
        mem.stalemateTurns = 0;
        mem.ignoreThreatsUntil = rogue.absoluteTurnNumber + (40 << min(5, mem.stalemates++));
    }
    if (threats->awakeCount > 0) {
        mem.lastThreatHealth = threatHealth;
        mem.lastThreatTurn = rogue.absoluteTurnNumber;
    }
}

/// @brief Retires a game that can't go any further.
static void abandonGame(void) {
    if (ap.settings.autoRestart || ap.headless) {
        recordKeystroke(QUIT_KEY, false, false);
        rogue.quit = true;
        gameOver("Got stuck", true);
    } else {
        ap.running = false;
        rogue.autoPlayingLevel = false;
        messageWithColor("The autopilot can't find a way forward. Over to you.", &badMessageColor, 0);
    }
}

/// @brief Decides on and performs one action.
/// @return False if nothing could be done
static boolean takeTurn(void) {
    threatList threats;

    findThreats(&threats);
    updateMemory(&threats);
    ap.resting = false;

    const boolean ignoringThreats = rogue.absoluteTurnNumber < mem.ignoreThreatsUntil;

    if (mem.decisionsThisTurn > 5) {
        return restOneTurn(); // time has to pass eventually
    }
    if (escapeHazard() || rogue.gameHasEnded) {
        return true;
    }
    if (player.status[STATUS_POISONED] * player.poisonAmount >= player.currentHP && useEmergencyItems(&threats)) {
        return true;
    }
    if (leaveShore()) {
        return true;
    }
    if (threats.adjacentCount == 0 && eatIfHungry()) {
        return true;
    }
    if (threats.count > 0 && !ignoringThreats && fight(&threats)) {
        return true;
    }
    if (rogue.gameHasEnded) {
        return true;
    }
    if (ignoringThreats && attackAdjacent(&threats, false)) {
        return true;
    }
    if (threats.awakeCount == 0) {
        if (shouldRest(&threats)) {
            ap.activity = "resting";
            ap.resting = true;
            mem.restTurns++;
            mem.rests++;
            mem.lastHealth = player.currentHP;
            mem.lastProgressTurn++;
            return restOneTurn();
        }
        mem.restTurns = 0;
        if (manageEquipment()) {
            ap.activity = "changing gear";
            return true;
        }
        if (manageItems(false)) {
            return true;
        }
    }
    return travelOn();
}

/// @brief Plays the current game until it ends or the player takes over.
void autopilotPlay(void) {
    brogueAssert(!rogue.playbackMode);

    ap.paused = false;
    confirmMessages();
    while (ap.running && !rogue.gameHasEnded) {
        const moment then = now();

        rogue.autoPlayingLevel = true;
        rogue.automationActive = (speeds[ap.settings.speed].turnDelay < 20);
        rogue.disturbed = false;

        const boolean acted = takeTurn();
        if (rogue.gameHasEnded) {
            break;
        }
        if (!acted || !timePassedSince(then)) {
            if (++mem.idleDecisions > 20 || rogue.absoluteTurnNumber > mem.lastProgressTurn + ABANDON_TURNS) {
                abandonGame();
                break;
            }
            restOneTurn();
        } else {
            mem.idleDecisions = 0;
        }
        if (!rogue.gameHasEnded && rogue.absoluteTurnNumber > mem.lastProgressTurn + ABANDON_TURNS) {
            abandonGame();
            break;
        }
        if (!rogue.gameHasEnded) {
            pauseBetweenTurns();
        }
    }

    rogue.autoPlayingLevel = false;
    rogue.automationActive = false;
    if (!rogue.gameHasEnded) {
        eraseStatusLine();
        displayLevel();
        refreshSideBar(-1, -1, false);
        message(KEYBOARD_LABELS ? "Idle mode off. Press 'A' to turn it back on." : "Idle mode off.", 0);
    } else if (!ap.settings.autoRestart && !ap.headless) {
        ap.running = false;
    }
}

/// @brief Notes the result of an idle game. Called once per game, when it ends.
void autopilotRecordResult(const char *result) {
    if (ap.headless) {
        printf("style=%s seed=%llu depth=%i turns=%lu gold=%lu attacks=%lu throws=%lu zaps=%lu rests=%lu retreats=%lu "
               "potions=%lu scrolls=%lu result=\"%s\"\n",
               style()->key, (unsigned long long) rogue.seed, rogue.deepestLevel, rogue.absoluteTurnNumber, rogue.gold,
               mem.attacks, mem.throws, mem.zaps, mem.rests, mem.retreats, mem.potions, mem.scrolls, result);
        fflush(stdout);
        return;
    }
    ap.settings.runs++;
    ap.settings.bestDepth = max(ap.settings.bestDepth, rogue.deepestLevel);
    ap.settings.bestGold = max(ap.settings.bestGold, (long) rogue.gold);
    writeSettingsToConfig(); // an idle session can last for days, so don't wait until the program exits
}

/// @brief Decides what happens after a game ends.
/// @return NG_NOTHING to go to the title screen
enum NGCommands autopilotNextCommand(void) {
    if (ap.headless) {
        if (--ap.headlessRunsLeft <= 0) {
            return NG_QUIT;
        }
        rogue.nextGameSeed = previousGameSeed + 1;
        return NG_NEW_GAME_WITH_SEED;
    }
    return ap.running ? NG_NEW_GAME : NG_NOTHING;
}
