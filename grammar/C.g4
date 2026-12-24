grammar C;

// A compact C99 grammar for Grammarinator. It is intentionally self-contained:
// whitespace is inserted by the fuzzer's serializer, so no WS lexer rule is
// needed here.

translationUnit
    : externalDeclaration* functionDefinition externalDeclaration*
    ;

externalDeclaration
    : functionDefinition
    | declaration
    ;

functionDefinition
    : declarationSpecifiers functionDeclarator compoundStatement
    ;

functionDeclarator
    : pointer* IDENT LPAREN parameterTypeList? RPAREN
    ;

declaration
    : declarationSpecifiers initDeclaratorList? SEMI
    ;

declarationSpecifiers
    : declarationSpecifier* typeSpecifier declarationSpecifier*
    ;

declarationSpecifier
    : storageClassSpecifier
    | typeSpecifier
    | typeQualifier
    | functionSpecifier
    ;

storageClassSpecifier
    : KW_TYPEDEF
    | KW_EXTERN
    | KW_STATIC
    | KW_AUTO
    | KW_REGISTER
    ;

typeSpecifier
    : KW_VOID
    | KW_CHAR
    | KW_SHORT
    | KW_INT
    | KW_LONG
    | KW_FLOAT
    | KW_DOUBLE
    | KW_SIGNED
    | KW_UNSIGNED
    | KW_BOOL
    | structOrUnionSpecifier
    | enumSpecifier
    ;

typeQualifier
    : KW_CONST
    | KW_VOLATILE
    | KW_RESTRICT
    ;

functionSpecifier
    : KW_INLINE
    | KW_NORETURN
    ;

structOrUnionSpecifier
    : structOrUnion IDENT? LBRACE structDeclarationList RBRACE
    | structOrUnion IDENT
    ;

structOrUnion
    : KW_STRUCT
    | KW_UNION
    ;

structDeclarationList
    : structDeclaration+
    ;

structDeclaration
    : specifierQualifierList structDeclaratorList? SEMI
    ;

specifierQualifierList
    : specifierQualifier+
    ;

specifierQualifier
    : typeSpecifier
    | typeQualifier
    ;

structDeclaratorList
    : structDeclarator (COMMA structDeclarator)*
    ;

structDeclarator
    : declarator
    | declarator? COLON constantExpression
    ;

enumSpecifier
    : KW_ENUM IDENT? LBRACE enumeratorList? RBRACE
    | KW_ENUM IDENT
    ;

enumeratorList
    : enumerator (COMMA enumerator)*
    ;

enumerator
    : IDENT (ASSIGN constantExpression)?
    ;

declarator
    : pointer* directDeclarator
    ;

directDeclarator
    : IDENT declaratorSuffix*
    | LPAREN declarator RPAREN declaratorSuffix*
    ;

declaratorSuffix
    : LBRACKET assignmentExpression? RBRACKET
    | LPAREN parameterTypeList? RPAREN
    ;

pointer
    : STAR typeQualifier*
    ;

parameterTypeList
    : parameterList (COMMA ELLIPSIS)?
    ;

parameterList
    : parameterDeclaration (COMMA parameterDeclaration)*
    ;

parameterDeclaration
    : declarationSpecifiers (declarator | abstractDeclarator)?
    ;

abstractDeclarator
    : pointer+
    ;

typeName
    : specifierQualifierList abstractDeclarator?
    ;

initializer
    : assignmentExpression
    | LBRACE initializerList? RBRACE
    ;

initializerList
    : designation? initializer (COMMA designation? initializer)* COMMA?
    ;

designation
    : designator+
    ;

designator
    : LBRACKET constantExpression RBRACKET
    | DOT IDENT
    ;

initDeclaratorList
    : initDeclarator (COMMA initDeclarator)*
    ;

initDeclarator
    : declarator (ASSIGN initializer)?
    ;

statement
    : labeledStatement
    | compoundStatement
    | expressionStatement
    | selectionStatement
    | iterationStatement
    | jumpStatement
    ;

labeledStatement
    : IDENT COLON statement
    | KW_CASE constantExpression COLON statement
    | KW_DEFAULT COLON statement
    ;

compoundStatement
    : LBRACE blockItem* RBRACE
    ;

blockItem
    : declaration
    | statement
    ;

expressionStatement
    : expression? SEMI
    ;

selectionStatement
    : KW_IF LPAREN expression RPAREN statement (KW_ELSE statement)?
    | KW_SWITCH LPAREN expression RPAREN statement
    ;

iterationStatement
    : KW_WHILE LPAREN expression RPAREN statement
    | KW_DO statement KW_WHILE LPAREN expression RPAREN SEMI
    | KW_FOR LPAREN forInit expression? SEMI expression? RPAREN statement
    ;

forInit
    : declaration
    | SEMI
    | expression SEMI
    ;

jumpStatement
    : (KW_BREAK | KW_CONTINUE) SEMI
    | KW_RETURN expression? SEMI
    | KW_GOTO IDENT SEMI
    ;

expression
    : assignmentExpression (COMMA assignmentExpression)*
    ;

assignmentExpression
    : conditionalExpression
    | unaryExpression assignmentOperator assignmentExpression
    ;

assignmentOperator
    : ASSIGN
    | ADD_ASSIGN
    | SUB_ASSIGN
    | MUL_ASSIGN
    | DIV_ASSIGN
    | MOD_ASSIGN
    | SHL_ASSIGN
    | SHR_ASSIGN
    | AND_ASSIGN
    | XOR_ASSIGN
    | OR_ASSIGN
    ;

conditionalExpression
    : logicalOrExpression (QUESTION expression COLON conditionalExpression)?
    ;

logicalOrExpression
    : logicalAndExpression (LOGICAL_OR logicalAndExpression)*
    ;

logicalAndExpression
    : inclusiveOrExpression (LOGICAL_AND inclusiveOrExpression)*
    ;

inclusiveOrExpression
    : exclusiveOrExpression (BIT_OR exclusiveOrExpression)*
    ;

exclusiveOrExpression
    : andExpression (BIT_XOR andExpression)*
    ;

andExpression
    : equalityExpression (BIT_AND equalityExpression)*
    ;

equalityExpression
    : relationalExpression ((EQ | NE) relationalExpression)*
    ;

relationalExpression
    : shiftExpression ((LT | GT | LE | GE) shiftExpression)*
    ;

shiftExpression
    : additiveExpression ((SHL | SHR) additiveExpression)*
    ;

additiveExpression
    : multiplicativeExpression ((ADD | SUB) multiplicativeExpression)*
    ;

multiplicativeExpression
    : castExpression ((STAR | DIV | MOD) castExpression)*
    ;

castExpression
    : unaryExpression
    | LPAREN typeName RPAREN castExpression
    ;

unaryExpression
    : postfixExpression
    | unaryOperator castExpression
    | KW_SIZEOF LPAREN typeName RPAREN
    | KW_SIZEOF unaryExpression
    ;

unaryOperator
    : INC
    | DEC
    | ADD
    | SUB
    | NOT
    | TILDE
    | STAR
    | BIT_AND
    ;

postfixExpression
    : primaryExpression postfixSuffix*
    ;

postfixSuffix
    : LBRACKET expression RBRACKET
    | LPAREN argumentExpressionList? RPAREN
    | DOT IDENT
    | ARROW IDENT
    | INC
    | DEC
    ;

primaryExpression
    : IDENT
    | INT_LITERAL
    | FLOAT_LITERAL
    | CHAR_LITERAL
    | STRING_LITERAL
    | LPAREN expression RPAREN
    ;

argumentExpressionList
    : assignmentExpression (COMMA assignmentExpression)*
    ;

constantExpression
    : conditionalExpression
    ;

// Keywords

KW_TYPEDEF   : 'typedef';
KW_EXTERN    : 'extern';
KW_STATIC    : 'static';
KW_AUTO      : 'auto';
KW_REGISTER  : 'register';
KW_VOID      : 'void';
KW_CHAR      : 'char';
KW_SHORT     : 'short';
KW_INT       : 'int';
KW_LONG      : 'long';
KW_FLOAT     : 'float';
KW_DOUBLE    : 'double';
KW_SIGNED    : 'signed';
KW_UNSIGNED  : 'unsigned';
KW_BOOL      : '_Bool';
KW_CONST     : 'const';
KW_VOLATILE  : 'volatile';
KW_RESTRICT  : 'restrict';
KW_INLINE    : 'inline';
KW_NORETURN  : '_Noreturn';
KW_STRUCT    : 'struct';
KW_UNION     : 'union';
KW_ENUM      : 'enum';
KW_CASE      : 'case';
KW_DEFAULT   : 'default';
KW_IF        : 'if';
KW_ELSE      : 'else';
KW_SWITCH    : 'switch';
KW_WHILE     : 'while';
KW_DO        : 'do';
KW_FOR       : 'for';
KW_BREAK     : 'break';
KW_CONTINUE  : 'continue';
KW_RETURN    : 'return';
KW_GOTO      : 'goto';
KW_SIZEOF    : 'sizeof';

// Identifiers and literals

IDENT
    : [a-zA-Z_] [a-zA-Z_0-9]*
    ;

INT_LITERAL
    : [0-9]+ [uUlL]*
    ;

FLOAT_LITERAL
    : [0-9]+ '.' [0-9]* ([eE] [0-9]+)? [fFlL]?
    | [0-9]+ [eE] [0-9]+ [fFlL]?
    ;

CHAR_LITERAL
    : '\'' ( [a-zA-Z0-9 ] | '\\' [nrtvf] | '\\' '\\' | '\\' 'x' [0-9a-fA-F]+ | '\\' [0-7] [0-7]? [0-7]? ) '\''
    ;

STRING_LITERAL
    : '"' ( [a-zA-Z0-9 _.,:;!?@#%^&*()+={}<>/|~] | '\\' [nrtvf] | '\\' '\\' | '\\' '"' | '\\' 'x' [0-9a-fA-F]+ | '\\' [0-7] [0-7]? [0-7]? )* '"'
    ;

// Operators and punctuators

ELLIPSIS    : '...';
ARROW       : '->';
INC         : '++';
DEC         : '--';
SHL         : '<<';
SHR         : '>>';
LE          : '<=';
GE          : '>=';
EQ          : '==';
NE          : '!=';
LOGICAL_AND : '&&';
LOGICAL_OR  : '||';
ADD_ASSIGN  : '+=';
SUB_ASSIGN  : '-=';
MUL_ASSIGN  : '*=';
DIV_ASSIGN  : '/=';
MOD_ASSIGN  : '%=';
AND_ASSIGN  : '&=';
XOR_ASSIGN  : '^=';
OR_ASSIGN   : '|=';
SHL_ASSIGN  : '<<=';
SHR_ASSIGN  : '>>=';

ASSIGN  : '=';
ADD     : '+';
SUB     : '-';
STAR    : '*';
DIV     : '/';
MOD     : '%';
BIT_AND : '&';
BIT_OR  : '|';
BIT_XOR : '^';
NOT     : '!';
TILDE   : '~';
LT      : '<';
GT      : '>';
QUESTION: '?';
COLON   : ':';
SEMI    : ';';
COMMA   : ',';
DOT     : '.';
LPAREN  : '(';
RPAREN  : ')';
LBRACKET: '[';
RBRACKET: ']';
LBRACE  : '{';
RBRACE  : '}';
