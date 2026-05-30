/************************************************************************
 *
 *  This is a skeleton to guide development of Othello engines that is intended
 *  to be used with the Ingenious Framework.
 *
 *  The skeleton has a simple random strategy that can be used as a starting
 *  point. The master thread (rank 0) currently runs the random strategy and
 *  handles the communication with the referee, and the worker threads currently
 *  do nothing. Some form of backtracking algorithm, minimax, negamax,
 *  alpha-beta pruning etc. in parallel should be implemented.
 *
 *  Therfore, skeleton code provided can be modified and altered to implement
 *  different strategies for the Othello game. However, the flow of
 *  communication with the referee, relies on the Ingenious Framework and should
 *  not be changed.
 *
 *  Each engine is wrapped in a process which communicates with the referee, by
 *  sending and receiving messages via the server hosted by the Ingenious
 *  Framework.
 *
 *  The communication enumes are defined in comms.h and are as follows:
 *      - GENERATE_MOVE: Referee is asking for a move to be made.
 *      - PLAY_MOVE: Referee is forwarding the opponent's move. For this engine
 *        to update the board state.
 *     - MATCH_RESET: Referee is asking for the board to be reset. Likely, for
 *        another game.
 *     - GAME_TERMINATION: Referee is asking for the game to be terminated.
 *
 *  IMPORTANT NOTE FOR DEBBUGING:
 *      - Print statements to stdout will most likely not be visible when
 *        running the engine with the Ingenious Framework. Therefore, it is
 *        recommended to print to a log file instead. The pointer to the log
 *        file is passed to the initialise_master function.
 *
 ************************************************************************/
#include "comms.h"
#include <arpa/inet.h>
#include <mpi.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>

#define BOARD_SIZE 8
#define EMPTY -1
#define BLACK 0
#define WHITE 1

#define MAX_MOVES 64
#define MAX_DEPTH 5
#define TIME_BUFFER 1000  // 1 second buffer

// Evaluation weights
#define CORNER_WEIGHT 25
#define EDGE_WEIGHT 5
#define MOBILITY_WEIGHT 10

const char *PLAYER_NAME_LOG = "my_player.log";

void run_master(int, char *[]);
int initialise_master(int, char *[], int *, int *, FILE **);

void initialise_board(void);
void free_board(void);
void print_board(FILE *);
void reset_board(FILE *);

void run_worker(int);

int parallel_minimax_strategy(int, FILE *);
void legal_moves(int *, int *, int);
int check_direction(int, int, int, int, int, int);
void make_move(int, int);
void flip_direction(int, int, int, int, int);

int minimax(int depth, int alpha, int beta, int maxing_player, int my_colour, int *best_move);
int evaluate_board(int my_colour);
int evaluate_board_1(int my_colour);
int evaluate_board_2(int my_colour);
void copy_board(int *dest, int *src);
void reset(int *src);

int *board;
int processes;
int alpha = -1000000;
int beta = 1000000;

int main(int argc, char *argv[]) {
    int rank;

    if (argc != 5) {
        printf("Usage: %s <inetaddress> <port> <time_limit> <player_colour>\n",
               argv[0]);
        return 1;
    }

    MPI_Init(&argc, &argv);
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &processes); // gets available processes

    /* each process initialises their own board */
    initialise_board();

    if (rank == 0) {
        run_master(argc, argv);
    } else {
        run_worker(rank);
    }

    free_board();
    MPI_Finalize();
    return 0;
}

/**
 * Runs the master process.
 *
 * @param argc command line argument count
 * @param argv command line argument vector
 */
void run_master(int argc, char *argv[]) {
    int msg_type, time_limit, my_colour, my_move, opp_move, running;
    FILE *fp;
    char *move;

    running = initialise_master(argc, argv, &time_limit, &my_colour, &fp);

    while (running) {
        msg_type = receive_message(&opp_move);
        if (msg_type == GENERATE_MOVE) { /* referee is asking for a move */
            my_move = parallel_minimax_strategy(my_colour, fp);

            if (my_move != -1) {
                make_move(my_move, my_colour);
                fprintf(fp, "\nPlacing piece in row: %d, column: %d\n",
                        my_move / BOARD_SIZE, my_move % BOARD_SIZE);
            } else {
                fprintf(fp, "\nOnly move is to pass\n");
            }

            /* convert move to char */
            move = malloc(sizeof(char) * 10);
            sprintf(move, "%d\n", my_move);
            send_move(move);
            free(move);

        } else if (msg_type == PLAY_MOVE) { /* referee is forwarding opponents move */
            if (opp_move < 0) {
                fprintf(fp, "\nOpponent had no moves, therefore passed.");
                continue;
            }

            fprintf(fp, "\nOpponent placing piece in row: %d, column: %d\n",
                    opp_move / BOARD_SIZE, opp_move % BOARD_SIZE);

            make_move(opp_move, (my_colour + 1) % 2);

        } else if (msg_type == GAME_TERMINATION) {
            fprintf(fp, "Game terminated.\n");
            fflush(fp);
            
            // Send termination signal to all workers
            int terminate = 0;
            for (int i = 1; i < processes; i++) {
                MPI_Send(&terminate, 1, MPI_INT, i, 5, MPI_COMM_WORLD);
            }
            running = 0;
        } else if (msg_type == MATCH_RESET) {
            fprintf(fp, "Match reset.\n");
            my_colour = (my_colour + 1) % 2;
            reset_board(fp);
            
            // Sync the board with all workers
            for (int i = 1; i < processes; i++) {
                MPI_Send(board, BOARD_SIZE * BOARD_SIZE, MPI_INT, i, 4, MPI_COMM_WORLD);
            }
        } else if (msg_type == UNKNOWN) {
            fprintf(fp, "Received unknown message type from referee.\n");
            fflush(fp);
            running = 0;
        }

        if (msg_type == GENERATE_MOVE || msg_type == PLAY_MOVE ||
            msg_type == MATCH_RESET) {
            print_board(fp);
            fprintf(fp, "message type: %d\n", msg_type);
            fflush(fp);
        }
    }
    fclose(fp);
}

/**
 * Parallel minimax strategy that distributes the search work among available processors.
 * Uses corner prioritization and worker processes for evaluating different moves.
 * 
 * @param my_colour colour of the player
 * @param fp pointer to the log file
 * @return the best move found
 */
int parallel_minimax_strategy(int my_colour, FILE *fp) {
    int number_of_moves;
    int *moves = malloc(sizeof(int) * MAX_MOVES);
    int best_move = -1;
    int best_score = -1000000;
    MPI_Status status;
    
    // Get all legal moves
    legal_moves(moves, &number_of_moves, my_colour);
    
    // Check for pass
    if (number_of_moves <= 0 || moves[0] == -1) {
        fprintf(fp, "\nNo legal moves, passing.\n");
        free(moves);
        return -1;
    }
    
    fprintf(fp, "\nFound %d legal moves\n", number_of_moves);
    
    // Always prioritize corner moves when available
    for (int i = 0; i < number_of_moves; i++) {
        int row = moves[i] / BOARD_SIZE;
        int col = moves[i] % BOARD_SIZE;
        if ((row == 0 || row == 7) && (col == 0 || col == 7)) {
            fprintf(fp, "\nCorner move detected - taking it immediately: %d\n", moves[i]);
            best_move = moves[i];
            free(moves);
            return best_move;
        }
    }
    
    // If only one move is available, play it without further calculation
    if (number_of_moves == 1) {
        fprintf(fp, "\nOnly one legal move available, playing it: %d\n", moves[0]);
        best_move = moves[0];
        free(moves);
        return best_move;
    }
    
    // Send current board state to all worker processes
    for (int i = 1; i < processes; i++) {
        MPI_Send(board, BOARD_SIZE * BOARD_SIZE, MPI_INT, i, 4, MPI_COMM_WORLD);
    }
    
    // Calculate how many workers to use and distribute moves
    int num_workers = processes - 1;
    int actual_workers = (number_of_moves < num_workers) ? number_of_moves : num_workers;
    int moves_per_worker = number_of_moves / actual_workers;
    int extra_moves = number_of_moves % actual_workers;
    int index = 0;
    
    fprintf(fp, "Distributing %d moves among %d workers\n", number_of_moves, actual_workers);
    
    // Distribute moves to worker processes
    for (int i = 1; i <= actual_workers; i++) {
        int worker_moves = moves_per_worker + (i <= extra_moves ? 1 : 0);
        if (worker_moves > 0) {
            MPI_Send(&worker_moves, 1, MPI_INT, i, 1, MPI_COMM_WORLD);
            MPI_Send(&moves[index], worker_moves, MPI_INT, i, 1, MPI_COMM_WORLD);
            MPI_Send(&my_colour, 1, MPI_INT, i, 1, MPI_COMM_WORLD);
            fprintf(fp, "Worker %d assigned %d moves starting at index %d\n", 
                    i, worker_moves, index);
            
            index += worker_moves;
        }
        fprintf(fp, "\nSent to processes with moves, colour and number of moves\n");
    }
    
    // Collect results from workers
    for (int i = 1; i <= actual_workers; i++) {
        int worker_best_move, worker_best_score;
        
        MPI_Recv(&worker_best_move, 1, MPI_INT, MPI_ANY_SOURCE, 2, MPI_COMM_WORLD, &status);
        MPI_Recv(&worker_best_score, 1, MPI_INT, status.MPI_SOURCE, 2, MPI_COMM_WORLD, &status);
        
        fprintf(fp, "Received from worker %d: move %d with score %d\n", 
                status.MPI_SOURCE, worker_best_move, worker_best_score);
        
        if (worker_best_score > best_score) {
            best_score = worker_best_score;
            best_move = worker_best_move;
        }
    }
    
    fprintf(fp, "Best move selected: %d with score %d\n", best_move, best_score);
    free(moves);
    return best_move;
}

/**
 * Runs the worker process - evaluates assigned moves using minimax.
 *
 * @param rank rank of the worker process
 */
void run_worker(int rank) {
    int running = 1;
    int num_moves, colour;
    int *moves = malloc(sizeof(int) * MAX_MOVES);
    int *new_board = malloc(sizeof(int) * BOARD_SIZE * BOARD_SIZE);
    int best_move = -1;
    int best_score = -1000000;
    int alpha_flag = 0;
    int beta_flag = 0;
    MPI_Status status;
    
    while (running) {
        
        // Check for termination message
        int terminate_flag = 0;
        MPI_Iprobe(0, 5, MPI_COMM_WORLD, &terminate_flag, &status);
        if (terminate_flag) {
            int term;
            MPI_Recv(&term, 1, MPI_INT, 0, 5, MPI_COMM_WORLD, &status);
            running = 0;
            continue;
        }
        
        // Check for board reset message
        int reset_flag = 0;
        MPI_Iprobe(0, 4, MPI_COMM_WORLD, &reset_flag, &status);
        if (reset_flag) {
            MPI_Recv(board, BOARD_SIZE * BOARD_SIZE, MPI_INT, 0, 4, MPI_COMM_WORLD, &status);
            continue;
        }
        
        // Check for work assignment
        int work_flag = 0;
        MPI_Iprobe(0, 1, MPI_COMM_WORLD, &work_flag, &status);
        if (work_flag) {
            // Receive the number of moves to evaluate
            MPI_Recv(&num_moves, 1, MPI_INT, 0, 1, MPI_COMM_WORLD, &status);

            if (num_moves == 0) {
                continue;
            }
            MPI_Recv(moves, num_moves, MPI_INT, 0, 1, MPI_COMM_WORLD, &status);
            MPI_Recv(&colour, 1, MPI_INT, 0, 1, MPI_COMM_WORLD, &status);
            
            best_move = -1;
            best_score = -1000000;
            
            // For each assigned move, run minimax and track the best move
            for (int i = 0; i < num_moves; i++) {
                // Save current board state
                copy_board(new_board, board);
                make_move(moves[i], colour);
                
                // Run minimax to evaluate this move
                int score = minimax(MAX_DEPTH - 1, -1000000, 1000000, 0, colour, NULL);
                MPI_Iprobe(0, 6, MPI_COMM_WORLD, &alpha_flag, &status);
                if (alpha_flag) {
                  MPI_Recv(&alpha, 1, MPI_INT, 0, 6, MPI_COMM_WORLD, &status);
                }
    
                MPI_Iprobe(0, 7, MPI_COMM_WORLD, &beta_flag, &status);
                if (beta_flag) {
                  MPI_Recv(&beta, 1, MPI_INT, 0, 7, MPI_COMM_WORLD, &status);
                }
                // Restore original board state
                reset(new_board);
                
                if (score > best_score) {
                    best_score = score;
                    best_move = moves[i];
                }
            }
            
            // Send results back to master
            MPI_Send(&best_move, 1, MPI_INT, 0, 2, MPI_COMM_WORLD);
            MPI_Send(&best_score, 1, MPI_INT, 0, 2, MPI_COMM_WORLD);
        }
    }
    
    free(moves);
    free(new_board);
}

/**
 * Minimax algorithm with alpha-beta pruning.
 *
 * @param depth current depth in the search tree
 * @param alpha alpha value for pruning
 * @param beta beta value for pruning
 * @param maxing_player whether this is a maximizing node
 * @param my_colour colour of the player
 * @param best_move pointer to store the best move (only used at the root)
 * @return the best score for this node
 */
int minimax(int depth, int alpha, int beta, int maxing_player, int my_colour, int *best_move) {
    // Base case - leaf node or maximum depth reached
    if (depth == 0) {
        //return evaluate_board(my_colour);  
        //return evaluate_board_2(my_colour);
        return evaluate_board_1(my_colour);
      
    }

    int opp_colour = (my_colour + 1) % 2;
    int current_colour = maxing_player ? my_colour : opp_colour;
    int number_of_moves;
    int *moves = malloc(sizeof(int) * MAX_MOVES);
    int new_board[BOARD_SIZE * BOARD_SIZE]; 
    legal_moves(moves, &number_of_moves, current_colour);
    // If no legal moves, pass and switch players or evaluate terminal position
    if (number_of_moves <= 0 || moves[0] == -1) {
        // Check if opponent also has no moves (terminal position)
        int opp_colour = (current_colour + 1) % 2;
        int opp_moves[MAX_MOVES];
        int opp_num_moves;
        legal_moves(opp_moves, &opp_num_moves, opp_colour);
        if (opp_num_moves <= 0 || opp_moves[0] == -1) {
            //int score = evaluate_board(my_colour);
            int score = evaluate_board_1(my_colour);
            //int score = evaluate_board_2(my_colour);
            free(moves);
            return score;
        }
        int score = minimax(depth - 1, alpha, beta, !maxing_player, my_colour, NULL);
        free(moves);
        return score;
    }
    copy_board(new_board, board);
    switch (maxing_player) {
    case 1: {  // maxing_player is true
        int max_eval = -1000000;
        for (int i = 0; i < number_of_moves; i++) {
            make_move(moves[i], current_colour);
            // Evaluate this move
            int evaluation = minimax(depth - 1, alpha, beta, 0, my_colour, NULL);
            reset(new_board);
            if (max_eval < evaluation) {
                max_eval = evaluation;
                if (best_move != NULL) {
                    *best_move = moves[i];
                }
            }  
            if (alpha > evaluation) {
              alpha = alpha;
            } else {
              alpha = evaluation;
            }
            // Alpha-beta pruning
            if (beta <= alpha) {
                break;
            }
        }
        //sends alpha value
        for (int i = 1; i < processes; i++) {
           MPI_Send(&alpha, 1, MPI_INT, 0, 6, MPI_COMM_WORLD);
        }
        free(moves);
        return max_eval;
    }
    case 0:  // maxing_player is false
    default: {
        int min_eval = 1000000;
        for (int i = 0; i < number_of_moves; i++) {
            make_move(moves[i], current_colour);   
            // Evaluate this move
            int evaluation = minimax(depth - 1, alpha, beta, 1, my_colour, NULL);
            reset(new_board);
            if (min_eval < evaluation) {
              min_eval = min_eval;
            } else {
              min_eval = evaluation;
            }
                       
            if (beta < evaluation) {
              beta = beta;
            } else {
              beta = evaluation;
            }
            
            
            // Alpha-beta pruning
            if (beta <= alpha) {
                break;
            }
        }
        //send beta value
        for (int i = 1; i < processes; i++) {
           MPI_Send(&beta, 1, MPI_INT, 0, 7, MPI_COMM_WORLD);
        }
        free(moves);
        return min_eval;
    }
}
}

/**
 * Custom board evaluation function that considers:
 * - Piece count
 * 
 * @param my_colour colour of the player
 * @return evaluation score from player's perspective
 */
int evaluate_board_2(int my_colour) {
    int opponent = (my_colour + 1) % 2;
    int player_score = 0, opponent_score = 0;
    int player_mobility = 0, opponent_mobility = 0;
    
    // Count pieces and apply special weights for corners and edges
    for (int i = 0; i < BOARD_SIZE; i++) {
        for (int j = 0; j < BOARD_SIZE; j++) {
            if (board[i * BOARD_SIZE + j] == my_colour) {
                player_score += 1;
            } else if (board[i * BOARD_SIZE + j] == opponent) {
                opponent_score += 1;
            }
        }
    }
    
    // Calculate mobility (number of legal moves)
    int player_moves[MAX_MOVES];
    int opponent_moves[MAX_MOVES];
    legal_moves(player_moves, &player_mobility, my_colour);
    legal_moves(opponent_moves, &opponent_mobility, opponent);
    int final_score = (player_score - opponent_score);
    return final_score;
}

/**
 * Custom board evaluation function that considers:
 * - Position-based weights (corners and edges are crucial)
 * - Mobility (having more move options is better)
 * - Piece count
 * 
 * @param my_colour colour of the player
 * @return evaluation score from player's perspective
 */
int evaluate_board_1(int my_colour) {
    int opponent = (my_colour + 1) % 2;
    int player_score = 0, opponent_score = 0;
    int player_mobility = 0, opponent_mobility = 0;
    
    // Count pieces and apply special weights for corners and edges
    for (int i = 0; i < BOARD_SIZE; i++) {
        for (int j = 0; j < BOARD_SIZE; j++) {
            if (board[i * BOARD_SIZE + j] == my_colour) { // Base piece value
                player_score += 1;
                // Corner bonus
                if ((i == 0 || i == BOARD_SIZE - 1) && (j == 0 || j == BOARD_SIZE - 1)) {
                    player_score += CORNER_WEIGHT;
                }
                // Edge bonus
                else if (i == 0 || i == BOARD_SIZE - 1 || j == 0 || j == BOARD_SIZE - 1) {
                    player_score += EDGE_WEIGHT;
                }
            } else if (board[i * BOARD_SIZE + j] == opponent) {
                opponent_score += 1;
                // Corner bonus
                if ((i == 0 || i == BOARD_SIZE - 1) && (j == 0 || j == BOARD_SIZE - 1)) {
                    opponent_score += CORNER_WEIGHT;
                }
                // Edge bonus
                else if (i == 0 || i == BOARD_SIZE - 1 || j == 0 || j == BOARD_SIZE - 1) {
                    opponent_score += EDGE_WEIGHT;
                }
            }
        }
    }
    
    // Calculate mobility (number of legal moves)
    int player_moves[MAX_MOVES];
    int opponent_moves[MAX_MOVES];
    legal_moves(player_moves, &player_mobility, my_colour);
    legal_moves(opponent_moves, &opponent_mobility, opponent);
    
    // Calculate final score
    int final_score = (player_score - opponent_score) +
                     MOBILITY_WEIGHT * (player_mobility - opponent_mobility);
    return final_score;
}

/**
 * Custom board evaluation function that considers:
 * - Position-based weights (corners and edges are crucial)
 * - Mobility (having more move options is better)
 * - Piece count
 * 
 * @param my_colour colour of the player
 * @return evaluation score from player's perspective
 */
int evaluate_board(int my_colour) {
    int score = 0;
    int opp_colour = (my_colour + 1) % 2;
    
    // Position weights - corners and edges are heavily weighted
    int weights[BOARD_SIZE * BOARD_SIZE] = {
        100, -20,  20,   5,   5,  20, -20, 100,
        -20, -40,  -5,  -5,  -5,  -5, -40, -20,
         20,  -5,  15,   3,   3,  15,  -5,  20,
          5,  -5,   3,   0,   0,   3,  -5,   5,
          5,  -5,   3,   0,   0,   3,  -5,   5,
         20,  -5,  15,   3,   3,  15,  -5,  20,
        -20, -40,  -5,  -5,  -5,  -5, -40, -20,
        100, -20,  20,   5,   5,  20, -20, 100
    };
    
    // Evaluate piece positions with weights
    for (int i = 0; i < BOARD_SIZE * BOARD_SIZE; i++) {
        if (board[i] == my_colour) {
            score += weights[i];
        } else if (board[i] == opp_colour) {
            score -= weights[i];
        }
    }
    
    // Evaluate mobility - having more moves is better
    int my_moves[MAX_MOVES], opp_moves[MAX_MOVES];
    int my_count, opp_count;
    legal_moves(my_moves, &my_count, my_colour);
    legal_moves(opp_moves, &opp_count, opp_colour);
    
    // Mobility bonus
    score += (my_count - opp_count) * 15;
    
    return score;
}

/**
 * Copy the content of one board to another.
 *
 * @param dest destination board
 * @param src source board
 */
void copy_board(int *dest, int *src) {
    memcpy(dest, src, sizeof(int) * BOARD_SIZE * BOARD_SIZE);
}

/**
 * Restore board state from saved copy
 *
 * @param src source board to restore from
 */
void reset(int *src) {
    memcpy(board, src, sizeof(int) * BOARD_SIZE * BOARD_SIZE);
}

/**
 * Resets the board to the initial state.
 *
 * @param fp pointer to the log file
 */
void reset_board(FILE *fp) {
    int mid = BOARD_SIZE / 2;
    memset(board, EMPTY, sizeof(int) * BOARD_SIZE * BOARD_SIZE);

    // Set up the initial four pieces in the middle
    board[mid * BOARD_SIZE + mid] = WHITE;
    board[(mid - 1) * BOARD_SIZE + (mid - 1)] = WHITE;
    board[mid * BOARD_SIZE + (mid - 1)] = BLACK;
    board[(mid - 1) * BOARD_SIZE + mid] = BLACK;

    fprintf(fp, "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");
    fprintf(fp, "~~~~~~~~~~~~~ NEW MATCH ~~~~~~~~~~~~\n");
    fprintf(fp, "~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");

    fprintf(fp, "New board state:\n");
}

void flip_direction(int x, int y, int dx, int dy, int my_colour) {
    int i = x + dx;
    int j = y + dy;

    // Move along the direction and flip pieces until we hit a piece of
    // my_colour
    while (i >= 0 && i < BOARD_SIZE && j >= 0 && j < BOARD_SIZE &&
           board[i * BOARD_SIZE + j] != my_colour) {
        board[i * BOARD_SIZE + j] = my_colour;
        i += dx;
        j += dy;
    }
}

/**
 * Applies the given move to the board.
 *
 * @param move move to apply
 * @param colour colour of the player
 */
void make_move(int move, int colour) {
    int row = move / BOARD_SIZE;
    int col = move % BOARD_SIZE;
    int opp_colour = (colour == WHITE) ? BLACK : WHITE;
    board[row * BOARD_SIZE + col] = colour;

    // Check and flip in all 8 directions
    for (int dx = -1; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++) {
            if (dx == 0 && dy == 0)
                continue; // Skip the current cell

            int i = row + dx;
            int j = col + dy;
            int found_opp = 0;

            // Move in the direction and check for opponent's pieces followed by
            // my piece
            while (i >= 0 && i < BOARD_SIZE && j >= 0 && j < BOARD_SIZE) {
                if (board[i * BOARD_SIZE + j] == opp_colour) {
                    found_opp = 1;
                    i += dx;
                    j += dy;
                } else if (board[i * BOARD_SIZE + j] == colour && found_opp) {
                    flip_direction(row, col, dx, dy, colour);
                    break; // Stop checking this direction as we've found a
                           // valid line
                } else {
                    break; // No valid line in this direction
                }
            }
        }
    }
}

/**
 * Checks if the given direction is valid. A direction is valid if it sandwiches
 * at least one of the opponent's pieces between the piece being placed and
 * another piece of the player's colour.
 *
 * @param x x-coordinate of the piece being placed
 * @param y y-coordinate of the piece being placed
 * @param dx x-direction to check
 * @param dy y-direction to check
 * @param my_colour colour of the player
 * @param opp_colour colour of the opponent
 * @return 1 if the direction is valid, 0 otherwise
 */
int check_direction(int x, int y, int dx, int dy, int my_colour,
                    int opp_colour) {
    int i = x + dx;
    int j = y + dy;
    int found_opp = 0; // Flag to check if at least one opponent piece is found

    while (i >= 0 && i < BOARD_SIZE && j >= 0 && j < BOARD_SIZE) {
        if (board[i * BOARD_SIZE + j] == opp_colour) {
            found_opp = 1;
            i += dx;
            j += dy;
        } else if (board[i * BOARD_SIZE + j] == my_colour && found_opp) {
            return 1; // Valid direction as it sandwiches opponent's pieces
        } else {
            return 0; // Either empty or own piece without sandwiching
                      // opponent's pieces
        }
    }
    return 0;
}

/**
 * Gets a list of legal moves for the current board, and stores them in the
 * moves array followed by a -1. Also stores the number of legal moves in the
 * number_of_moves variable.
 *
 * @param moves array to store the legal moves in
 * @param number_of_moves variable to store the number of legal moves in
 * @param my_colour colour of the player
 */
void legal_moves(int *moves, int *number_of_moves, int my_colour) {
    int opp_colour = (my_colour == WHITE) ? BLACK : WHITE;
    *number_of_moves = 0;

    for (int i = 0; i < BOARD_SIZE; i++) {
        for (int j = 0; j < BOARD_SIZE; j++) {
            if (board[i * BOARD_SIZE + j] != EMPTY)
                continue;

            int moveFound = 0; // Flag to indicate if a legal move is found for the cell

            // Check all 8 directions from the current cell
            for (int dx = -1; dx <= 1 && !moveFound; dx++) {
                for (int dy = -1; dy <= 1 && !moveFound; dy++) {
                    if (dx == 0 && dy == 0)
                        continue; // Skip checking the current cell

                    if (check_direction(i, j, dx, dy, my_colour, opp_colour)) {
                        moves[(*number_of_moves)++] = i * BOARD_SIZE + j;
                        moveFound = 1; // A legal move is found, no need to
                                       // check other directions
                    }
                }
            }
        }
    }

    moves[*number_of_moves] = -1; // End of moves
}

/**
 * Initialises the board for the game.
 */
void initialise_board(void) {
    int mid = BOARD_SIZE / 2;

    board = malloc(sizeof(int) * BOARD_SIZE * BOARD_SIZE);
    memset(board, EMPTY, sizeof(int) * BOARD_SIZE * BOARD_SIZE);

    /* plave initial pieces */
    board[mid * BOARD_SIZE + mid] = WHITE;
    board[(mid - 1) * BOARD_SIZE + (mid - 1)] = WHITE;
    board[mid * BOARD_SIZE + (mid - 1)] = BLACK;
    board[(mid - 1) * BOARD_SIZE + mid] = BLACK;
}

/**
 * Prints the board to the given file with improved aesthetics.
 *
 * @param fp pointer to the file to print to
 */
void print_board(FILE *fp) {
    if (fp == NULL) {
        return; // File pointer is not valid
    }

    fprintf(fp, "  ");
    for (int i = 0; i < BOARD_SIZE; ++i) {
        fprintf(fp, "%d ", i); // Print column numbers
    }
    fprintf(fp, "\n");

    for (int i = 0; i < BOARD_SIZE; ++i) {
        fprintf(fp, "%d ", i); // Print row numbers
        for (int j = 0; j < BOARD_SIZE; ++j) {
            if (board[i * BOARD_SIZE + j] == EMPTY) {
                fprintf(fp, ". "); // Print a dot for empty spaces
            } else if (board[i * BOARD_SIZE + j] == BLACK) {
                fprintf(fp, "B "); // Print B for Black pieces
            } else if (board[i * BOARD_SIZE + j] == WHITE) {
                fprintf(fp, "W "); // Print W for White pieces
            }
        }
        fprintf(fp, "\n");
    }
}

/**
 * Frees the memory allocated for the board.
 */
void free_board(void) { free(board); }

/**
 * Initialises the master process for communication with the IF wrapper and set
 * up the log file.
 * @param argc command line argument count
 * @param argv command line argument vector
 * @param time_limit time limit for the game
 * @param my_colour colour of the player
 * @param fp pointer to the log file
 * @return 1 if initialisation was successful, 0 otherwise
 */
int initialise_master(int argc, char *argv[], int *time_limit, int *my_colour,
                      FILE **fp) {
    unsigned long int ip = inet_addr(argv[1]);
    int port = atoi(argv[2]);
    *time_limit = atoi(argv[3]);
    *my_colour = atoi(argv[4]);

    /* open file for logging */
    *fp = fopen(PLAYER_NAME_LOG, "w");

    if (*fp == NULL) {
        printf("Could not open log file\n");
        return 0;
    }

    fprintf(*fp, "Initialising communication.\n");

    /* initialise comms to IF wrapper */
    if (!initialise_comms(ip, port)) {
        printf("Could not initialise comms\n");
        return 0;
    }

    fprintf(*fp, "Communication initialised \n");

    fprintf(*fp, "Let the game begin...\n");
    fprintf(*fp, "My name: %s\n", PLAYER_NAME_LOG);
    fprintf(*fp, "My colour: %d\n", *my_colour);
    fprintf(*fp, "Board size: %d\n", BOARD_SIZE);
    fprintf(*fp, "Time limit: %d\n", *time_limit);
    fprintf(*fp, "-----------------------------------\n");
    print_board(*fp);

    fflush(*fp);

    return 1;
}
