/**
 * Tetris Game library, platform and display agnostic
 * Original: Jacob Bokor, jacobbokor.com (MIT License), 03/2024
 * Fixes applied for ESP32-S3:
 *   - get_elapsed_us: use tv_sec for correct cross-second elapsed time
 *   - create_game: initialize last_gravity_tick_usec
 */

#include "tetris.h"

/* ── Board init ─────────────────────────────────────────────────────────────── */

TetrisBoard init_board(void) {
    TetrisBoard b;
    for (int i = 0; i < TETRIS_ROWS; i++)
        for (int j = 0; j < TETRIS_COLS; j++)
            b.board[i][j] = -1;
    b.highest_occupied_cell = TETRIS_ROWS - 1;
    return b;
}

/* ── Game lifecycle ─────────────────────────────────────────────────────────── */

TetrisGame *create_game(void) {
    TetrisGame *tg = malloc(sizeof(TetrisGame));
    tg->board       = init_board();
    tg->active_board = init_board();
    tg->game_over   = false;
    tg->level       = 1;
    tg->score       = 0;
    tg->gravity_tick_rate_usec       = GRAVITY_TICK_RATE_INITIAL;
    tg->lines_cleared_since_last_level = 0;
    /* Initialize gravity timer to now so first drop starts from a clean state */
    gettimeofday(&tg->last_gravity_tick_usec, NULL);
    return tg;
}

void end_game(TetrisGame *tg) {
    free(tg);
}

/* ── Main tick ──────────────────────────────────────────────────────────────── */

bool tg_tick(TetrisGame *tg, enum player_move move) {
    check_do_piece_gravity(tg);
    check_and_spawn_new_piece(tg);
    render_active_board(tg);

    if (check_game_over(tg))
        return false;

    switch (move) {
    case T_NONE:
        break;
    case T_UP:
        if (test_piece_rotate(&tg->board, tg->active_piece))
            tg->active_piece.orientation = (tg->active_piece.orientation + 1) % 4;
        break;
    case T_DOWN:
        if (check_valid_move(tg, move))
            tg->active_piece.loc.row += 1;
        break;
    case T_LEFT:
        if (check_valid_move(tg, move))
            tg->active_piece.loc.col -= 1;
        break;
    case T_RIGHT:
        if (check_valid_move(tg, move))
            tg->active_piece.loc.col += 1;
        break;
    case T_PLAYPAUSE:
    case T_QUIT:
    default:
        break;
    }
    return true;
}

/* ── Board rendering ────────────────────────────────────────────────────────── */

TetrisBoard render_active_board(TetrisGame *tg) {
    TetrisBoard gameboard = tg->board;
    TetrisPiece tp        = tg->active_piece;

    tetris_location tp_cells[NUM_CELLS_IN_TETROMINO];
    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++)
        tp_cells[i] = TETROMINOS[tp.ptype][tp.orientation][i];

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        tetris_location off = tp_cells[i];
        int row = tp.loc.row + off.row;
        int col = tp.loc.col + off.col;
        if (row < 0 || row >= TETRIS_ROWS || col < 0 || col >= TETRIS_COLS)
            continue;
        gameboard.board[row][col] = tp.ptype;
    }

    tg->active_board = gameboard;
    return gameboard;
}

/* ── Score / level ──────────────────────────────────────────────────────────── */

static void tg_update_score(TetrisGame *tg, uint8_t lines_cleared) {
    if (lines_cleared > 4) lines_cleared = 4;

    tg->score += tg->level * points_per_line_cleared[lines_cleared];
    tg->lines_cleared_since_last_level += lines_cleared;

    if (tg->lines_cleared_since_last_level >= 10) {
        tg->level += 1;
        tg->lines_cleared_since_last_level %= 10;
        if (tg->gravity_tick_rate_usec > GRAVITY_TICK_RATE_FLOOR)
            tg->gravity_tick_rate_usec -= GRAVITY_TICK_RATE_DELTA;
    }
}

/* ── Piece spawn ────────────────────────────────────────────────────────────── */

TetrisPiece create_rand_piece(TetrisGame *tg) {
    TetrisPiece p;
    p.ptype       = rand() % NUM_TETROMINOS;
    p.orientation = 0;
    p.loc.col     = TETRIS_COLS / 2 - 1;
    p.loc.row     = 1;
    p.falling     = true;
    tg->active_piece = p;
    return p;
}

/* ── Move validation ────────────────────────────────────────────────────────── */

bool check_valid_move(TetrisGame *tg, uint8_t player_move) {
    TetrisPiece tp = tg->active_piece;
    tetris_location tp_cells[NUM_CELLS_IN_TETROMINO];
    memcpy(tp_cells, TETROMINOS[tp.ptype][tp.orientation], sizeof(tp_cells));

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        tp_cells[i].row += tp.loc.row;
        tp_cells[i].col += tp.loc.col;
    }

    tetris_location offset = {0, 0};
    switch (player_move) {
    case T_NONE:
        return true;
    case T_DOWN:
        offset.row = 1; offset.col = 0;
        break;
    case T_LEFT:
        offset.row = 0; offset.col = -1;
        break;
    case T_RIGHT:
        offset.row = 0; offset.col = 1;
        break;
    default:
        return false;
    }

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        if (!test_piece_offset(&tg->board, tp_cells[i], offset))
            return false;
    }
    return true;
}

bool test_piece_offset(TetrisBoard *tb, tetris_location global_loc,
                       tetris_location move_offset) {
    int row = global_loc.row + move_offset.row;
    int col = global_loc.col + move_offset.col;

    if (row < 0 || row >= TETRIS_ROWS || col < 0 || col >= TETRIS_COLS)
        return false;
    return (tb->board[row][col] == -1);
}

bool test_piece_rotate(TetrisBoard *tb, const TetrisPiece tp) {
    uint8_t next_ori = (tp.orientation + 1) % 4;
    tetris_location tp_cells[NUM_CELLS_IN_TETROMINO];
    memcpy(tp_cells, TETROMINOS[tp.ptype][next_ori], sizeof(tp_cells));

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        int row = tp.loc.row + tp_cells[i].row;
        int col = tp.loc.col + tp_cells[i].col;
        if (row < 0 || row >= TETRIS_ROWS || col < 0 || col >= TETRIS_COLS)
            return false;
        if (tb->board[row][col] != -1)
            return false;
    }
    return true;
}

/* ── Gravity ────────────────────────────────────────────────────────────────── */

bool check_do_piece_gravity(TetrisGame *tg) {
    struct timeval now;
    gettimeofday(&now, NULL);

    int32_t elapsed = get_elapsed_us(tg->last_gravity_tick_usec, now);
    if (elapsed > (int32_t)tg->gravity_tick_rate_usec) {
        if (check_valid_move(tg, T_DOWN)) {
            tg->active_piece.loc.row += 1;
            tg->last_gravity_tick_usec = now;
        } else {
            tg->active_piece.falling = false;
            return false;
        }
    } else {
        return false;
    }
    return true;
}

/* ── Row clearing ───────────────────────────────────────────────────────────── */

bool check_filled_row(TetrisGame *tg, const uint8_t row) {
    for (int c = 0; c < TETRIS_COLS; c++)
        if (tg->board.board[row][c] == -1) return false;
    return true;
}

void clear_rows(TetrisGame *tg, uint8_t top_row, uint8_t num_rows) {
    /* Shift all rows above top_row downward by num_rows */
    for (int col = 0; col < TETRIS_COLS; col++) {
        for (int row = top_row + num_rows - 1; row >= (int)num_rows; row--)
            tg->board.board[row][col] = tg->board.board[row - num_rows][col];
        for (int row = 0; row < num_rows; row++)
            tg->board.board[row][col] = BG_COLOR;
    }
    if (tg->board.highest_occupied_cell + num_rows < TETRIS_ROWS)
        tg->board.highest_occupied_cell += num_rows;
}

uint8_t check_and_clear_rows(TetrisGame *tg, tetris_location *tp_cells) {
    uint8_t rows_to_clear[4];
    uint8_t rows_idx = 0;
    uint8_t piece_max_row = TETRIS_ROWS;

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        uint8_t r = (uint8_t)tp_cells[i].row;
        if (r >= TETRIS_ROWS) continue;

        if (check_filled_row(tg, r)) {
            if (!val_in_arr(r, rows_to_clear, rows_idx))
                rows_to_clear[rows_idx++] = r;
        }
        if (r < piece_max_row) piece_max_row = r;
    }

    if (piece_max_row < tg->board.highest_occupied_cell)
        tg->board.highest_occupied_cell = piece_max_row;

    if (rows_idx > 0) {
        uint8_t top = smallest_in_arr(rows_to_clear, rows_idx);
        clear_rows(tg, top, rows_idx);
    }
    return rows_idx;
}

/* ── Piece landing ──────────────────────────────────────────────────────────── */

bool check_and_spawn_new_piece(TetrisGame *tg) {
    if (tg->active_piece.falling) return false;

    TetrisPiece tp = tg->active_piece;
    tetris_location tp_cells[NUM_CELLS_IN_TETROMINO];

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        tp_cells[i] = TETROMINOS[tp.ptype][tp.orientation][i];
        tp_cells[i].row += tp.loc.row;
        tp_cells[i].col += tp.loc.col;
    }

    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        int r = tp_cells[i].row, c = tp_cells[i].col;
        if (r >= 0 && r < TETRIS_ROWS && c >= 0 && c < TETRIS_COLS)
            tg->board.board[r][c] = tp.ptype;
    }

    uint8_t cleared = check_and_clear_rows(tg, tp_cells);
    if (cleared > 0) tg_update_score(tg, cleared);

    create_rand_piece(tg);
    return true;
}

/* ── Game over ──────────────────────────────────────────────────────────────── */

bool check_game_over(TetrisGame *tg) {
    if (tg->board.highest_occupied_cell <= 2) {
        tg->game_over = true;
        return true;
    }
    return false;
}

/* ── Utilities ──────────────────────────────────────────────────────────────── */

bool val_in_arr(const uint8_t val, uint8_t arr[], const uint8_t arr_len) {
    for (uint8_t i = 0; i < arr_len; i++)
        if (arr[i] == val) return true;
    return false;
}

uint8_t smallest_in_arr(uint8_t arr[], const uint8_t arr_size) {
    uint8_t v = 255;
    for (uint8_t i = 0; i < arr_size; i++)
        if (arr[i] < v) v = arr[i];
    return v;
}

/* Fixed: accounts for tv_sec so cross-second timing is correct */
int32_t get_elapsed_us(struct timeval before, struct timeval after) {
    return (int32_t)((after.tv_sec  - before.tv_sec)  * 1000000L +
                     (after.tv_usec - before.tv_usec));
}

/* ── Tetromino definitions ──────────────────────────────────────────────────── */

const tetris_location TETROMINOS[NUM_TETROMINOS][NUM_ORIENTATIONS][NUM_CELLS_IN_TETROMINO] = {
    /* S */ {{{0,0},{1,0},{1,1},{2,1}}, {{1,0},{1,1},{0,1},{0,2}},
             {{0,0},{1,0},{1,1},{2,1}}, {{1,0},{1,1},{0,1},{0,2}}},
    /* Z */ {{{0,1},{1,0},{1,1},{2,0}}, {{0,0},{0,1},{1,1},{1,2}},
             {{0,1},{1,0},{1,1},{2,0}}, {{0,0},{0,1},{1,1},{1,2}}},
    /* T */ {{{0,0},{0,1},{0,2},{1,1}}, {{0,0},{0,1},{1,1},{-1,1}},
             {{1,0},{1,1},{0,1},{1,2}}, {{0,1},{1,1},{-1,1},{0,2}}},
    /* L */ {{{0,0},{1,0},{2,0},{2,1}}, {{0,1},{1,-1},{1,0},{1,1}},
             {{0,0},{0,1},{1,1},{2,1}}, {{1,0},{1,1},{1,2},{2,0}}},
    /* J */ {{{0,1},{1,1},{2,0},{2,1}}, {{0,0},{0,1},{0,2},{1,2}},
             {{0,0},{0,1},{1,0},{2,0}}, {{0,0},{1,0},{1,1},{1,2}}},
    /* SQ*/ {{{0,0},{0,1},{1,0},{1,1}}, {{0,0},{0,1},{1,0},{1,1}},
             {{0,0},{0,1},{1,0},{1,1}}, {{0,0},{0,1},{1,0},{1,1}}},
    /* I */ {{{0,0},{0,1},{0,2},{0,3}}, {{0,0},{1,0},{2,0},{3,0}},
             {{0,0},{0,1},{0,2},{0,3}}, {{0,0},{1,0},{2,0},{3,0}}},
};
