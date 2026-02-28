/**
 * Tetris Game library header file
 * Original: Jacob Bokor, jacobbokor.com (MIT License), 03/2024
 * Ported to ESP32-S3 320×480 display: 10-col × 20-row board
 */

#ifndef TETRIS_GAME_H
#define TETRIS_GAME_H

#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

/* Board dimensions for 320×480 display: 10 cols × 24px = 240px, 20 rows × 24px = 480px */
#define TETRIS_ROWS 20
#define TETRIS_COLS 10

#define NUM_TETROMINOS          7
#define NUM_ORIENTATIONS        4
#define NUM_CELLS_IN_TETROMINO  4

#define GRAVITY_TICK_RATE_DELTA    10000
#define GRAVITY_TICK_RATE_INITIAL 500000   /* 0.5 s per drop (beginner-friendly) */
#define GRAVITY_TICK_RATE_FLOOR    40000   /* 0.04 s per drop (max speed) */

static const uint16_t points_per_line_cleared[5] = {0, 100, 300, 500, 800};

enum piece_type  { S_PIECE, Z_PIECE, T_PIECE, L_PIECE, J_PIECE, SQ_PIECE, I_PIECE };
enum piece_colors{ S_CELL_COLOR, Z_CELL_COLOR, T_CELL_COLOR, L_CELL_COLOR,
                   J_CELL_COLOR, SQ_CELL_COLOR, I_CELL_COLOR };
#define BG_COLOR -1

enum player_move { T_NONE, T_UP, T_DOWN, T_LEFT, T_RIGHT, T_PLAYPAUSE, T_QUIT };

typedef struct tetris_location {
    int8_t row;
    int8_t col;
} tetris_location;

extern const tetris_location TETROMINOS[NUM_TETROMINOS][NUM_ORIENTATIONS][NUM_CELLS_IN_TETROMINO];

typedef struct TetrisPiece {
    enum piece_type ptype;
    tetris_location loc;
    uint8_t orientation;
    bool falling;
} TetrisPiece;

typedef struct TetrisBoard {
    int8_t  board[TETRIS_ROWS][TETRIS_COLS];
    uint8_t highest_occupied_cell;
} TetrisBoard;

typedef struct TetrisGame {
    TetrisBoard  board;
    TetrisBoard  active_board;
    TetrisPiece  active_piece;
    bool         game_over;
    uint32_t     score;
    uint32_t     level;
    uint32_t     gravity_tick_rate_usec;
    uint8_t      lines_cleared_since_last_level;
    struct timeval last_gravity_tick_usec;
} TetrisGame;

/* Public API */
TetrisGame *create_game(void);
void        end_game(TetrisGame *tg);
TetrisBoard init_board(void);

bool tg_tick(TetrisGame *tg, enum player_move move);

TetrisBoard render_active_board(TetrisGame *tg);
bool        check_and_spawn_new_piece(TetrisGame *tg);
TetrisPiece create_rand_piece(TetrisGame *tg);

bool check_valid_move(TetrisGame *tg, uint8_t player_move);
bool test_piece_offset(TetrisBoard *tb, tetris_location global_loc,
                       tetris_location move_offset);
bool test_piece_rotate(TetrisBoard *tb, const TetrisPiece tp);
bool check_do_piece_gravity(TetrisGame *tg);

bool    check_filled_row(TetrisGame *tg, uint8_t row);
uint8_t check_and_clear_rows(TetrisGame *tg, tetris_location *tp_cells);
void    clear_rows(TetrisGame *tg, uint8_t top_row, uint8_t num_rows);
bool    check_game_over(TetrisGame *tg);

bool    val_in_arr(const uint8_t val, uint8_t arr[], const uint8_t arr_len);
int32_t get_elapsed_us(struct timeval before, struct timeval after);
uint8_t smallest_in_arr(uint8_t arr[], const uint8_t arr_size);

#endif /* TETRIS_GAME_H */
