/* A Bison parser, made by GNU Bison 3.8.2.  */

/* Bison interface for Yacc-like parsers in C

   Copyright (C) 1984, 1989-1990, 2000-2015, 2018-2021 Free Software Foundation,
   Inc.

   This program is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.  */

/* As a special exception, you may create a larger work that contains
   part or all of the Bison parser skeleton and distribute that work
   under terms of your choice, so long as that work isn't itself a
   parser generator using the skeleton or a modified version thereof
   as a parser skeleton.  Alternatively, if you modify or redistribute
   the parser skeleton itself, you may (at your option) remove this
   special exception, which will cause the skeleton and the resulting
   Bison output files to be licensed under the GNU General Public
   License without this special exception.

   This special exception was added by the Free Software Foundation in
   version 2.2 of Bison.  */

/* DO NOT RELY ON FEATURES THAT ARE NOT DOCUMENTED in the manual,
   especially those whose name start with YY_ or yy_.  They are
   private implementation details that can be changed or removed.  */

#ifndef YY_YY_FLAGEXP_H_INCLUDED
# define YY_YY_FLAGEXP_H_INCLUDED
/* Debug traces.  */
#ifndef YYDEBUG
# define YYDEBUG 0
#endif
#if YYDEBUG
extern int yydebug;
#endif

/* Token kinds.  */
#ifndef YYTOKENTYPE
# define YYTOKENTYPE
  enum yytokentype
  {
    YYEMPTY = -2,
    YYEOF = 0,                     /* "end of file"  */
    YYerror = 256,                 /* error  */
    YYUNDEF = 257,                 /* "invalid token"  */
    DATESTR = 258,                 /* DATESTR  */
    GAPSTR = 259,                  /* GAPSTR  */
    PHSTR = 260,                   /* PHSTR  */
    TIMESTR = 261,                 /* TIMESTR  */
    ADDRSTR = 262,                 /* ADDRSTR  */
    PATHSTR = 263,                 /* PATHSTR  */
    ANYSTR = 264,                  /* ANYSTR  */
    IDENT = 265,                   /* IDENT  */
    NUMBER = 266,                  /* NUMBER  */
    AROP = 267,                    /* AROP  */
    LOGOP = 268,                   /* LOGOP  */
    EQ = 269,                      /* EQ  */
    NE = 270,                      /* NE  */
    GT = 271,                      /* GT  */
    GE = 272,                      /* GE  */
    LT = 273,                      /* LT  */
    LE = 274,                      /* LE  */
    AND = 275,                     /* AND  */
    OR = 276,                      /* OR  */
    NOT = 277,                     /* NOT  */
    XOR = 278,                     /* XOR  */
    LB = 279,                      /* LB  */
    RB = 280,                      /* RB  */
    COMMA = 281,                   /* COMMA  */
    ADDRESS = 282,                 /* ADDRESS  */
    ITIME = 283,                   /* ITIME  */
    CONNSTR = 284,                 /* CONNSTR  */
    SPEED = 285,                   /* SPEED  */
    CONNECT = 286,                 /* CONNECT  */
    PHONE = 287,                   /* PHONE  */
    MAILER = 288,                  /* MAILER  */
    CID = 289,                     /* CID  */
    FLTIME = 290,                  /* FLTIME  */
    FLDATE = 291,                  /* FLDATE  */
    EXEC = 292,                    /* EXEC  */
    FLLINE = 293,                  /* FLLINE  */
    PORT = 294,                    /* PORT  */
    FLFILE = 295,                  /* FLFILE  */
    HOST = 296,                    /* HOST  */
    SFREE = 297                    /* SFREE  */
  };
  typedef enum yytokentype yytoken_kind_t;
#endif
/* Token kinds.  */
#define YYEMPTY -2
#define YYEOF 0
#define YYerror 256
#define YYUNDEF 257
#define DATESTR 258
#define GAPSTR 259
#define PHSTR 260
#define TIMESTR 261
#define ADDRSTR 262
#define PATHSTR 263
#define ANYSTR 264
#define IDENT 265
#define NUMBER 266
#define AROP 267
#define LOGOP 268
#define EQ 269
#define NE 270
#define GT 271
#define GE 272
#define LT 273
#define LE 274
#define AND 275
#define OR 276
#define NOT 277
#define XOR 278
#define LB 279
#define RB 280
#define COMMA 281
#define ADDRESS 282
#define ITIME 283
#define CONNSTR 284
#define SPEED 285
#define CONNECT 286
#define PHONE 287
#define MAILER 288
#define CID 289
#define FLTIME 290
#define FLDATE 291
#define EXEC 292
#define FLLINE 293
#define PORT 294
#define FLFILE 295
#define HOST 296
#define SFREE 297

/* Value type.  */
#if ! defined YYSTYPE && ! defined YYSTYPE_IS_DECLARED
typedef int YYSTYPE;
# define YYSTYPE_IS_TRIVIAL 1
# define YYSTYPE_IS_DECLARED 1
#endif


extern YYSTYPE yylval;


int yyparse (void);


#endif /* !YY_YY_FLAGEXP_H_INCLUDED  */
