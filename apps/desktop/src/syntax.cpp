// SPDX-License-Identifier: MPL-2.0

#include "syntax.h"

#include <ILexer.h>
#include <Lexilla.h>
#include <SciLexer.h>
#include <Scintilla.h>
#include <ScintillaEditBase.h>

#include <QFont>
#include <QHash>
#include <QPalette>
#include <QRegularExpression>

#include <utility>
#include <vector>

namespace dirhatch {

namespace {

// What a lexer style shows. Each language maps its lexer's styles to these.
enum class Kind {
    Comment,
    String,
    Number,
    Keyword,
    Type,
    Preprocessor,
    Error,
    Tag,
    Attribute,
    Heading,
    Added,
    Deleted,
    Variable,
    Regex,
};

struct Language
{
    QString name;
    const char *lexer;
    // File name patterns (wildcards, ignoring case).
    QStringList patterns;
    // Programs in a "#!" line.
    QStringList interpreters;
    std::vector<const char *> keywords;
    std::vector<std::pair<int, Kind>> styles;
    std::vector<std::pair<const char *, const char *>> properties;
};

const char *const cKeywords =
    "alignas alignof asm auto bool break case catch char char8_t char16_t char32_t class "
    "co_await co_return co_yield concept const const_cast consteval constexpr constinit "
    "continue decltype default delete do double dynamic_cast else enum explicit export "
    "extern false float for friend goto if inline int long mutable namespace new noexcept "
    "nullptr operator override private protected public register reinterpret_cast requires "
    "return short signed sizeof static static_assert static_cast struct switch template this "
    "thread_local throw true try typedef typeid typename union unsigned using virtual void "
    "volatile wchar_t while final";
const char *const javaKeywords =
    "abstract assert boolean break byte case catch char class const continue default do "
    "double else enum extends final finally float for goto if implements import instanceof "
    "int interface long native new package private protected public return short static "
    "strictfp super switch synchronized this throw throws transient try void volatile while "
    "true false null var record sealed permits yield fun val when object companion data "
    "override open internal lateinit suspend";
const char *const csKeywords =
    "abstract as base bool break byte case catch char checked class const continue decimal "
    "default delegate do double else enum event explicit extern false finally fixed float "
    "for foreach goto if implicit in int interface internal is lock long namespace new null "
    "object operator out override params private protected public readonly ref return sbyte "
    "sealed short sizeof stackalloc static string struct switch this throw true try typeof "
    "uint ulong unchecked unsafe ushort using virtual void volatile while var async await "
    "record init required";
const char *const jsKeywords =
    "abstract any as async await boolean break case catch class const constructor continue "
    "debugger declare default delete do else enum export extends false finally for from "
    "function get if implements import in instanceof interface keyof let module namespace "
    "never new null number of package private protected public readonly return set static "
    "string super switch symbol this throw true try type typeof undefined unknown var void "
    "while with yield";
const char *const goKeywords =
    "break case chan const continue default defer else fallthrough for func go goto if "
    "import interface map package range return select struct switch type var true false "
    "nil iota";
const char *const goTypes =
    "any bool byte comparable complex64 complex128 error float32 float64 int int8 int16 "
    "int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr";
const char *const pythonKeywords =
    "False None True and as assert async await break case class continue def del elif else "
    "except finally for from global if import in is lambda match nonlocal not or pass raise "
    "return try type while with yield";
const char *const shellKeywords =
    "alias bg bind break builtin case cd command compgen complete continue declare dirs "
    "disown do done echo elif else enable esac eval exec exit export fc fg fi for function "
    "getopts hash help history if in jobs kill let local logout popd printf pushd pwd read "
    "readonly return select set shift shopt source suspend test then time times trap type "
    "typeset ulimit umask unalias unset until wait while";
const char *const sqlKeywords =
    "add all alter and any as asc begin between by case check column commit constraint "
    "create cross database default delete desc distinct drop else end exists foreign from "
    "full grant group having if in index inner insert into is join key left like limit not "
    "null offset on or order outer primary references returning revoke right rollback "
    "select set table then to transaction trigger truncate union unique update using values "
    "view when where with";
const char *const rustKeywords =
    "as async await break const continue crate dyn else enum extern false fn for if impl in "
    "let loop match mod move mut pub ref return self Self static struct super trait true "
    "type union unsafe use where while";
const char *const luaKeywords =
    "and break do else elseif end false for function goto if in local nil not or repeat "
    "return then true until while";
const char *const rubyKeywords =
    "BEGIN END alias and begin break case class def defined? do else elsif end ensure false "
    "for if in module next nil not or redo rescue retry return self super then true undef "
    "unless until when while yield";
const char *const perlKeywords =
    "chomp chop chr close die do each else elsif eval exists exit for foreach if keys last "
    "local my next no open our package print printf push require return shift sort split "
    "sub unless unshift until use wantarray warn while";
const char *const powershellKeywords =
    "begin break catch class continue data define do dynamicparam else elseif end enum exit "
    "filter finally for foreach from function if in param process return switch throw trap "
    "try until using var while";
const char *const batchKeywords =
    "call cd chdir cls copy del dir echo else endlocal errorlevel exist exit for goto if md "
    "mkdir move not nul pause popd pushd rd rem ren rename rmdir set setlocal shift start "
    "type";

// C-like languages share the cpp lexer.
std::vector<std::pair<int, Kind>> cStyles()
{
    return {{SCE_C_COMMENT, Kind::Comment},
            {SCE_C_COMMENTLINE, Kind::Comment},
            {SCE_C_COMMENTDOC, Kind::Comment},
            {SCE_C_COMMENTLINEDOC, Kind::Comment},
            {SCE_C_COMMENTDOCKEYWORD, Kind::Comment},
            {SCE_C_PREPROCESSORCOMMENT, Kind::Comment},
            {SCE_C_NUMBER, Kind::Number},
            {SCE_C_WORD, Kind::Keyword},
            {SCE_C_WORD2, Kind::Type},
            {SCE_C_GLOBALCLASS, Kind::Type},
            {SCE_C_STRING, Kind::String},
            {SCE_C_CHARACTER, Kind::String},
            {SCE_C_STRINGRAW, Kind::String},
            {SCE_C_VERBATIM, Kind::String},
            {SCE_C_TRIPLEVERBATIM, Kind::String},
            {SCE_C_HASHQUOTEDSTRING, Kind::String},
            {SCE_C_STRINGEOL, Kind::Error},
            {SCE_C_REGEX, Kind::Regex},
            {SCE_C_PREPROCESSOR, Kind::Preprocessor},
            {SCE_C_ESCAPESEQUENCE, Kind::Regex}};
}

std::vector<std::pair<int, Kind>> markupStyles()
{
    return {{SCE_H_TAG, Kind::Tag},
            {SCE_H_TAGEND, Kind::Tag},
            {SCE_H_TAGUNKNOWN, Kind::Tag},
            {SCE_H_XMLSTART, Kind::Tag},
            {SCE_H_XMLEND, Kind::Tag},
            {SCE_H_ATTRIBUTE, Kind::Attribute},
            {SCE_H_ATTRIBUTEUNKNOWN, Kind::Attribute},
            {SCE_H_DOUBLESTRING, Kind::String},
            {SCE_H_SINGLESTRING, Kind::String},
            {SCE_H_VALUE, Kind::String},
            {SCE_H_NUMBER, Kind::Number},
            {SCE_H_COMMENT, Kind::Comment},
            {SCE_H_XCCOMMENT, Kind::Comment},
            {SCE_H_SGML_COMMENT, Kind::Comment},
            {SCE_H_ENTITY, Kind::Variable},
            {SCE_H_CDATA, Kind::String},
            {SCE_H_SGML_DEFAULT, Kind::Preprocessor},
            {SCE_H_SGML_COMMAND, Kind::Preprocessor}};
}

const std::vector<Language> &table()
{
    static const std::vector<Language> languages = {
        {QStringLiteral("C/C++"),
         "cpp",
         {QStringLiteral("*.c"), QStringLiteral("*.h"), QStringLiteral("*.cc"),
          QStringLiteral("*.cpp"), QStringLiteral("*.cxx"), QStringLiteral("*.hh"),
          QStringLiteral("*.hpp"), QStringLiteral("*.hxx"), QStringLiteral("*.ino"),
          QStringLiteral("*.m"), QStringLiteral("*.mm"), QStringLiteral("*.proto")},
         {},
         {cKeywords},
         cStyles(),
         {}},
        {QStringLiteral("C#"), "cpp", {QStringLiteral("*.cs")}, {}, {csKeywords}, cStyles(), {}},
        {QStringLiteral("Go"),
         "cpp",
         {QStringLiteral("*.go")},
         {},
         {goKeywords, goTypes},
         cStyles(),
         {{"lexer.cpp.backquoted.strings", "1"}}},
        {QStringLiteral("Java/Kotlin"),
         "cpp",
         {QStringLiteral("*.java"), QStringLiteral("*.kt"), QStringLiteral("*.kts"),
          QStringLiteral("*.gradle"), QStringLiteral("*.groovy"), QStringLiteral("*.scala")},
         {},
         {javaKeywords},
         cStyles(),
         {}},
        {QStringLiteral("JavaScript/TypeScript"),
         "cpp",
         {QStringLiteral("*.js"), QStringLiteral("*.mjs"), QStringLiteral("*.cjs"),
          QStringLiteral("*.jsx"), QStringLiteral("*.ts"), QStringLiteral("*.mts"),
          QStringLiteral("*.tsx"), QStringLiteral("*.qml")},
         {QStringLiteral("node"), QStringLiteral("deno"), QStringLiteral("bun")},
         {jsKeywords},
         cStyles(),
         {{"lexer.cpp.backquoted.strings", "2"}}},
        {QStringLiteral("Rust"),
         "rust",
         {QStringLiteral("*.rs")},
         {},
         {rustKeywords},
         {{SCE_RUST_COMMENTBLOCK, Kind::Comment},
          {SCE_RUST_COMMENTLINE, Kind::Comment},
          {SCE_RUST_COMMENTBLOCKDOC, Kind::Comment},
          {SCE_RUST_COMMENTLINEDOC, Kind::Comment},
          {SCE_RUST_NUMBER, Kind::Number},
          {SCE_RUST_WORD, Kind::Keyword},
          {SCE_RUST_WORD2, Kind::Type},
          {SCE_RUST_STRING, Kind::String},
          {SCE_RUST_STRINGR, Kind::String},
          {SCE_RUST_CHARACTER, Kind::String},
          {SCE_RUST_BYTESTRING, Kind::String},
          {SCE_RUST_BYTESTRINGR, Kind::String},
          {SCE_RUST_BYTECHARACTER, Kind::String},
          {SCE_RUST_CSTRING, Kind::String},
          {SCE_RUST_CSTRINGR, Kind::String},
          {SCE_RUST_LIFETIME, Kind::Variable},
          {SCE_RUST_MACRO, Kind::Preprocessor},
          {SCE_RUST_LEXERROR, Kind::Error}},
         {}},
        {QStringLiteral("Python"),
         "python",
         {QStringLiteral("*.py"), QStringLiteral("*.pyw"), QStringLiteral("*.pyi"),
          QStringLiteral("SConstruct"), QStringLiteral("SConscript")},
         {QStringLiteral("python")},
         {pythonKeywords},
         {{SCE_P_COMMENTLINE, Kind::Comment},
          {SCE_P_COMMENTBLOCK, Kind::Comment},
          {SCE_P_NUMBER, Kind::Number},
          {SCE_P_STRING, Kind::String},
          {SCE_P_CHARACTER, Kind::String},
          {SCE_P_TRIPLE, Kind::String},
          {SCE_P_TRIPLEDOUBLE, Kind::String},
          {SCE_P_FSTRING, Kind::String},
          {SCE_P_FCHARACTER, Kind::String},
          {SCE_P_FTRIPLE, Kind::String},
          {SCE_P_FTRIPLEDOUBLE, Kind::String},
          {SCE_P_WORD, Kind::Keyword},
          {SCE_P_WORD2, Kind::Type},
          {SCE_P_CLASSNAME, Kind::Type},
          {SCE_P_DEFNAME, Kind::Type},
          {SCE_P_DECORATOR, Kind::Preprocessor},
          {SCE_P_STRINGEOL, Kind::Error}},
         {}},
        {QStringLiteral("Shell"),
         "bash",
         {QStringLiteral("*.sh"), QStringLiteral("*.bash"), QStringLiteral("*.zsh"),
          QStringLiteral("*.ksh"), QStringLiteral(".bashrc"), QStringLiteral(".bash_profile"),
          QStringLiteral(".bash_logout"), QStringLiteral(".bash_aliases"), QStringLiteral(".zshrc"),
          QStringLiteral(".zshenv"), QStringLiteral(".zprofile"), QStringLiteral(".zlogin"),
          QStringLiteral(".profile"), QStringLiteral("*.bats"), QStringLiteral("PKGBUILD"),
          QStringLiteral("Dockerfile"), QStringLiteral("Dockerfile.*"),
          QStringLiteral("*.dockerfile"), QStringLiteral("Containerfile")},
         {QStringLiteral("sh"), QStringLiteral("bash"), QStringLiteral("zsh"),
          QStringLiteral("ksh"), QStringLiteral("dash"), QStringLiteral("ash")},
         {shellKeywords},
         {{SCE_SH_ERROR, Kind::Error},
          {SCE_SH_COMMENTLINE, Kind::Comment},
          {SCE_SH_NUMBER, Kind::Number},
          {SCE_SH_WORD, Kind::Keyword},
          {SCE_SH_STRING, Kind::String},
          {SCE_SH_CHARACTER, Kind::String},
          {SCE_SH_SCALAR, Kind::Variable},
          {SCE_SH_PARAM, Kind::Variable},
          {SCE_SH_BACKTICKS, Kind::Preprocessor},
          {SCE_SH_HERE_DELIM, Kind::String},
          {SCE_SH_HERE_Q, Kind::String}},
         {}},
        {QStringLiteral("PowerShell"),
         "powershell",
         {QStringLiteral("*.ps1"), QStringLiteral("*.psm1"), QStringLiteral("*.psd1")},
         {QStringLiteral("pwsh")},
         {powershellKeywords},
         {{SCE_POWERSHELL_COMMENT, Kind::Comment},
          {SCE_POWERSHELL_COMMENTSTREAM, Kind::Comment},
          {SCE_POWERSHELL_STRING, Kind::String},
          {SCE_POWERSHELL_CHARACTER, Kind::String},
          {SCE_POWERSHELL_HERE_STRING, Kind::String},
          {SCE_POWERSHELL_HERE_CHARACTER, Kind::String},
          {SCE_POWERSHELL_NUMBER, Kind::Number},
          {SCE_POWERSHELL_VARIABLE, Kind::Variable},
          {SCE_POWERSHELL_KEYWORD, Kind::Keyword},
          {SCE_POWERSHELL_CMDLET, Kind::Type},
          {SCE_POWERSHELL_ALIAS, Kind::Type},
          {SCE_POWERSHELL_FUNCTION, Kind::Type}},
         {}},
        {QStringLiteral("Batch"),
         "batch",
         {QStringLiteral("*.bat"), QStringLiteral("*.cmd")},
         {},
         {batchKeywords},
         {{SCE_BAT_COMMENT, Kind::Comment},
          {SCE_BAT_WORD, Kind::Keyword},
          {SCE_BAT_LABEL, Kind::Preprocessor},
          {SCE_BAT_COMMAND, Kind::Type},
          {SCE_BAT_IDENTIFIER, Kind::Variable}},
         {}},
        {QStringLiteral("JSON"),
         "json",
         {QStringLiteral("*.json"), QStringLiteral("*.jsonc"), QStringLiteral("*.json5"),
          QStringLiteral("*.geojson"), QStringLiteral("*.webmanifest"),
          QStringLiteral("*.code-workspace"), QStringLiteral(".babelrc"),
          QStringLiteral(".eslintrc")},
         {},
         {"true false null"},
         {{SCE_JSON_NUMBER, Kind::Number},
          {SCE_JSON_STRING, Kind::String},
          {SCE_JSON_STRINGEOL, Kind::Error},
          {SCE_JSON_PROPERTYNAME, Kind::Attribute},
          {SCE_JSON_ESCAPESEQUENCE, Kind::Regex},
          {SCE_JSON_LINECOMMENT, Kind::Comment},
          {SCE_JSON_BLOCKCOMMENT, Kind::Comment},
          {SCE_JSON_KEYWORD, Kind::Keyword},
          {SCE_JSON_ERROR, Kind::Error}},
         {{"lexer.json.allow.comments", "1"}, {"lexer.json.escape.sequence", "1"}}},
        {QStringLiteral("YAML"),
         "yaml",
         {QStringLiteral("*.yaml"), QStringLiteral("*.yml"), QStringLiteral(".clang-format"),
          QStringLiteral(".clang-tidy")},
         {},
         {"true false yes no on off null"},
         {{SCE_YAML_COMMENT, Kind::Comment},
          {SCE_YAML_IDENTIFIER, Kind::Attribute},
          {SCE_YAML_KEYWORD, Kind::Keyword},
          {SCE_YAML_NUMBER, Kind::Number},
          {SCE_YAML_REFERENCE, Kind::Variable},
          {SCE_YAML_DOCUMENT, Kind::Heading},
          {SCE_YAML_ERROR, Kind::Error}},
         {}},
        {QStringLiteral("TOML"),
         "toml",
         {QStringLiteral("*.toml"), QStringLiteral("Cargo.lock")},
         {},
         {"true false"},
         {{SCE_TOML_COMMENT, Kind::Comment},
          {SCE_TOML_KEYWORD, Kind::Keyword},
          {SCE_TOML_NUMBER, Kind::Number},
          {SCE_TOML_TABLE, Kind::Heading},
          {SCE_TOML_KEY, Kind::Attribute},
          {SCE_TOML_ERROR, Kind::Error},
          {SCE_TOML_STRING_SQ, Kind::String},
          {SCE_TOML_STRING_DQ, Kind::String},
          {SCE_TOML_TRIPLE_STRING_SQ, Kind::String},
          {SCE_TOML_TRIPLE_STRING_DQ, Kind::String},
          {SCE_TOML_ESCAPECHAR, Kind::Regex},
          {SCE_TOML_DATETIME, Kind::Number},
          {SCE_TOML_STRINGEOL, Kind::Error}},
         {}},
        {QStringLiteral("INI/Config"),
         "props",
         {QStringLiteral("*.ini"), QStringLiteral("*.cfg"), QStringLiteral("*.conf"),
          QStringLiteral("*.properties"), QStringLiteral("*.env"), QStringLiteral(".env"),
          QStringLiteral(".env.*"), QStringLiteral("*.service"), QStringLiteral("*.socket"),
          QStringLiteral("*.timer"), QStringLiteral("*.desktop"), QStringLiteral(".gitconfig"),
          QStringLiteral(".gitmodules"), QStringLiteral(".editorconfig"), QStringLiteral("*.reg"),
          QStringLiteral("*.inf"), QStringLiteral("config")},
         {},
         {},
         {{SCE_PROPS_COMMENT, Kind::Comment},
          {SCE_PROPS_SECTION, Kind::Heading},
          {SCE_PROPS_ASSIGNMENT, Kind::Keyword},
          {SCE_PROPS_DEFVAL, Kind::Variable},
          {SCE_PROPS_KEY, Kind::Attribute}},
         {}},
        {QStringLiteral("XML"),
         "xml",
         {QStringLiteral("*.xml"), QStringLiteral("*.xsd"), QStringLiteral("*.xsl"),
          QStringLiteral("*.xslt"), QStringLiteral("*.svg"), QStringLiteral("*.plist"),
          QStringLiteral("*.ui"), QStringLiteral("*.qrc"), QStringLiteral("*.csproj"),
          QStringLiteral("*.vcxproj"), QStringLiteral("*.props"), QStringLiteral("*.targets"),
          QStringLiteral("*.xaml"), QStringLiteral("pom.xml")},
         {},
         {},
         markupStyles(),
         {}},
        {QStringLiteral("HTML"),
         "hypertext",
         {QStringLiteral("*.html"), QStringLiteral("*.htm"), QStringLiteral("*.xhtml"),
          QStringLiteral("*.vue"), QStringLiteral("*.php")},
         {QStringLiteral("php")},
         {},
         markupStyles(),
         {}},
        {QStringLiteral("CSS"),
         "css",
         {QStringLiteral("*.css"), QStringLiteral("*.scss"), QStringLiteral("*.less")},
         {},
         {},
         {{SCE_CSS_TAG, Kind::Tag},
          {SCE_CSS_CLASS, Kind::Type},
          {SCE_CSS_ID, Kind::Type},
          {SCE_CSS_PSEUDOCLASS, Kind::Keyword},
          {SCE_CSS_PSEUDOELEMENT, Kind::Keyword},
          {SCE_CSS_IDENTIFIER, Kind::Attribute},
          {SCE_CSS_IDENTIFIER2, Kind::Attribute},
          {SCE_CSS_IDENTIFIER3, Kind::Attribute},
          {SCE_CSS_VALUE, Kind::Number},
          {SCE_CSS_COMMENT, Kind::Comment},
          {SCE_CSS_IMPORTANT, Kind::Preprocessor},
          {SCE_CSS_DIRECTIVE, Kind::Preprocessor},
          {SCE_CSS_GROUP_RULE, Kind::Preprocessor},
          {SCE_CSS_DOUBLESTRING, Kind::String},
          {SCE_CSS_SINGLESTRING, Kind::String},
          {SCE_CSS_VARIABLE, Kind::Variable}},
         {{"lexer.css.scss.language", "1"}}},
        {QStringLiteral("Markdown"),
         "markdown",
         {QStringLiteral("*.md"), QStringLiteral("*.markdown"), QStringLiteral("*.mdx")},
         {},
         {},
         {{SCE_MARKDOWN_STRONG1, Kind::Keyword},
          {SCE_MARKDOWN_STRONG2, Kind::Keyword},
          {SCE_MARKDOWN_EM1, Kind::Type},
          {SCE_MARKDOWN_EM2, Kind::Type},
          {SCE_MARKDOWN_HEADER1, Kind::Heading},
          {SCE_MARKDOWN_HEADER2, Kind::Heading},
          {SCE_MARKDOWN_HEADER3, Kind::Heading},
          {SCE_MARKDOWN_HEADER4, Kind::Heading},
          {SCE_MARKDOWN_HEADER5, Kind::Heading},
          {SCE_MARKDOWN_HEADER6, Kind::Heading},
          {SCE_MARKDOWN_ULIST_ITEM, Kind::Preprocessor},
          {SCE_MARKDOWN_OLIST_ITEM, Kind::Preprocessor},
          {SCE_MARKDOWN_BLOCKQUOTE, Kind::Comment},
          {SCE_MARKDOWN_HRULE, Kind::Preprocessor},
          {SCE_MARKDOWN_LINK, Kind::Attribute},
          {SCE_MARKDOWN_CODE, Kind::String},
          {SCE_MARKDOWN_CODE2, Kind::String},
          {SCE_MARKDOWN_CODEBK, Kind::String},
          {SCE_MARKDOWN_FRONT_MARK, Kind::Comment},
          {SCE_MARKDOWN_FRONT, Kind::Comment},
          {SCE_MARKDOWN_FRONT_KEY, Kind::Attribute}},
         {}},
        {QStringLiteral("Makefile"),
         "makefile",
         {QStringLiteral("Makefile"), QStringLiteral("makefile"), QStringLiteral("GNUmakefile"),
          QStringLiteral("*.mk"), QStringLiteral("*.mak")},
         {QStringLiteral("make")},
         {},
         {{SCE_MAKE_COMMENT, Kind::Comment},
          {SCE_MAKE_PREPROCESSOR, Kind::Preprocessor},
          {SCE_MAKE_IDENTIFIER, Kind::Variable},
          {SCE_MAKE_TARGET, Kind::Keyword},
          {SCE_MAKE_IDEOL, Kind::Error}},
         {}},
        {QStringLiteral("CMake"),
         "cmake",
         {QStringLiteral("CMakeLists.txt"), QStringLiteral("*.cmake")},
         {},
         {},
         {{SCE_CMAKE_COMMENT, Kind::Comment},
          {SCE_CMAKE_STRINGDQ, Kind::String},
          {SCE_CMAKE_STRINGLQ, Kind::String},
          {SCE_CMAKE_STRINGRQ, Kind::String},
          {SCE_CMAKE_COMMANDS, Kind::Keyword},
          {SCE_CMAKE_PARAMETERS, Kind::Attribute},
          {SCE_CMAKE_VARIABLE, Kind::Variable},
          {SCE_CMAKE_STRINGVAR, Kind::Variable},
          {SCE_CMAKE_WHILEDEF, Kind::Keyword},
          {SCE_CMAKE_FOREACHDEF, Kind::Keyword},
          {SCE_CMAKE_IFDEFINEDEF, Kind::Keyword},
          {SCE_CMAKE_MACRODEF, Kind::Keyword},
          {SCE_CMAKE_NUMBER, Kind::Number}},
         {}},
        {QStringLiteral("SQL"),
         "sql",
         {QStringLiteral("*.sql")},
         {},
         {sqlKeywords},
         {{SCE_SQL_COMMENT, Kind::Comment},
          {SCE_SQL_COMMENTLINE, Kind::Comment},
          {SCE_SQL_COMMENTDOC, Kind::Comment},
          {SCE_SQL_COMMENTLINEDOC, Kind::Comment},
          {SCE_SQL_NUMBER, Kind::Number},
          {SCE_SQL_WORD, Kind::Keyword},
          {SCE_SQL_WORD2, Kind::Type},
          {SCE_SQL_STRING, Kind::String},
          {SCE_SQL_CHARACTER, Kind::String},
          {SCE_SQL_QUOTEDIDENTIFIER, Kind::Variable}},
         {}},
        {QStringLiteral("Lua"),
         "lua",
         {QStringLiteral("*.lua")},
         {QStringLiteral("lua")},
         {luaKeywords},
         {{SCE_LUA_COMMENT, Kind::Comment},
          {SCE_LUA_COMMENTLINE, Kind::Comment},
          {SCE_LUA_COMMENTDOC, Kind::Comment},
          {SCE_LUA_NUMBER, Kind::Number},
          {SCE_LUA_WORD, Kind::Keyword},
          {SCE_LUA_STRING, Kind::String},
          {SCE_LUA_CHARACTER, Kind::String},
          {SCE_LUA_LITERALSTRING, Kind::String},
          {SCE_LUA_PREPROCESSOR, Kind::Preprocessor},
          {SCE_LUA_LABEL, Kind::Preprocessor},
          {SCE_LUA_STRINGEOL, Kind::Error}},
         {}},
        {QStringLiteral("Ruby"),
         "ruby",
         {QStringLiteral("*.rb"), QStringLiteral("*.rake"), QStringLiteral("*.gemspec"),
          QStringLiteral("Gemfile"), QStringLiteral("Rakefile"), QStringLiteral("Vagrantfile")},
         {QStringLiteral("ruby")},
         {rubyKeywords},
         {{SCE_RB_ERROR, Kind::Error},
          {SCE_RB_COMMENTLINE, Kind::Comment},
          {SCE_RB_POD, Kind::Comment},
          {SCE_RB_NUMBER, Kind::Number},
          {SCE_RB_WORD, Kind::Keyword},
          {SCE_RB_STRING, Kind::String},
          {SCE_RB_CHARACTER, Kind::String},
          {SCE_RB_STRING_Q, Kind::String},
          {SCE_RB_STRING_QQ, Kind::String},
          {SCE_RB_CLASSNAME, Kind::Type},
          {SCE_RB_DEFNAME, Kind::Type},
          {SCE_RB_MODULE_NAME, Kind::Type},
          {SCE_RB_REGEX, Kind::Regex},
          {SCE_RB_SYMBOL, Kind::Variable},
          {SCE_RB_GLOBAL, Kind::Variable},
          {SCE_RB_INSTANCE_VAR, Kind::Variable},
          {SCE_RB_CLASS_VAR, Kind::Variable}},
         {}},
        {QStringLiteral("Perl"),
         "perl",
         {QStringLiteral("*.pl"), QStringLiteral("*.pm"), QStringLiteral("*.t")},
         {QStringLiteral("perl")},
         {perlKeywords},
         {{SCE_PL_ERROR, Kind::Error},
          {SCE_PL_COMMENTLINE, Kind::Comment},
          {SCE_PL_POD, Kind::Comment},
          {SCE_PL_NUMBER, Kind::Number},
          {SCE_PL_WORD, Kind::Keyword},
          {SCE_PL_STRING, Kind::String},
          {SCE_PL_CHARACTER, Kind::String},
          {SCE_PL_STRING_Q, Kind::String},
          {SCE_PL_STRING_QQ, Kind::String},
          {SCE_PL_SCALAR, Kind::Variable},
          {SCE_PL_ARRAY, Kind::Variable},
          {SCE_PL_HASH, Kind::Variable},
          {SCE_PL_REGEX, Kind::Regex},
          {SCE_PL_REGSUBST, Kind::Regex}},
         {}},
        {QStringLiteral("Diff"),
         "diff",
         {QStringLiteral("*.diff"), QStringLiteral("*.patch"), QStringLiteral("*.rej")},
         {},
         {},
         {{SCE_DIFF_COMMENT, Kind::Comment},
          {SCE_DIFF_COMMAND, Kind::Keyword},
          {SCE_DIFF_HEADER, Kind::Heading},
          {SCE_DIFF_POSITION, Kind::Preprocessor},
          {SCE_DIFF_DELETED, Kind::Deleted},
          {SCE_DIFF_ADDED, Kind::Added},
          {SCE_DIFF_CHANGED, Kind::Variable},
          {SCE_DIFF_PATCH_ADD, Kind::Added},
          {SCE_DIFF_PATCH_DELETE, Kind::Deleted}},
         {}},
    };
    return languages;
}

const Language *find(const QString &name)
{
    for (const Language &language : table()) {
        if (language.name == name)
            return &language;
    }
    return nullptr;
}

sptr_t rgb(QColor color)
{
    return sptr_t(color.red() | (color.green() << 8) | (color.blue() << 16));
}

sptr_t rgba(QColor color)
{
    return rgb(color) | (sptr_t(color.alpha()) << 24);
}

bool isDark(const QPalette &palette)
{
    return palette.color(QPalette::Base).lightness() < 128;
}

QColor color(Kind kind, bool dark)
{
    // Close to the default light and dark themes of common code editors.
    switch (kind) {
    case Kind::Comment:
        return dark ? QColor(0x6A, 0x99, 0x55) : QColor(0x00, 0x80, 0x00);
    case Kind::String:
        return dark ? QColor(0xCE, 0x91, 0x78) : QColor(0xA3, 0x15, 0x15);
    case Kind::Number:
        return dark ? QColor(0xB5, 0xCE, 0xA8) : QColor(0x09, 0x86, 0x58);
    case Kind::Keyword:
        return dark ? QColor(0x56, 0x9C, 0xD6) : QColor(0x00, 0x00, 0xFF);
    case Kind::Type:
        return dark ? QColor(0x4E, 0xC9, 0xB0) : QColor(0x26, 0x7F, 0x99);
    case Kind::Preprocessor:
        return dark ? QColor(0xC5, 0x86, 0xC0) : QColor(0xAF, 0x00, 0xDB);
    case Kind::Error:
        return dark ? QColor(0xF4, 0x47, 0x47) : QColor(0xCD, 0x31, 0x31);
    case Kind::Tag:
        return dark ? QColor(0x56, 0x9C, 0xD6) : QColor(0x80, 0x00, 0x00);
    case Kind::Attribute:
        return dark ? QColor(0x9C, 0xDC, 0xFE) : QColor(0xE5, 0x00, 0x00);
    case Kind::Heading:
        return dark ? QColor(0x56, 0x9C, 0xD6) : QColor(0x04, 0x51, 0xA5);
    case Kind::Added:
        return dark ? QColor(0x81, 0xB8, 0x8B) : QColor(0x58, 0x7C, 0x0C);
    case Kind::Deleted:
        return dark ? QColor(0xF1, 0x4C, 0x4C) : QColor(0xAD, 0x07, 0x07);
    case Kind::Variable:
        return dark ? QColor(0x9C, 0xDC, 0xFE) : QColor(0x00, 0x10, 0x80);
    case Kind::Regex:
        return dark ? QColor(0xD7, 0xBA, 0x7D) : QColor(0x81, 0x1F, 0x3F);
    }
    return {};
}

QRegularExpression wildcard(const QString &pattern)
{
    return QRegularExpression(QRegularExpression::wildcardToRegularExpression(pattern),
                              QRegularExpression::CaseInsensitiveOption);
}

} // namespace

QString languageForFile(const QString &fileName, const QByteArray &firstLine)
{
    static QHash<QString, QRegularExpression> patterns;
    for (const Language &language : table()) {
        for (const QString &pattern : language.patterns) {
            auto it = patterns.find(pattern);
            if (it == patterns.end())
                it = patterns.insert(pattern, wildcard(pattern));
            if (it->match(fileName).hasMatch())
                return language.name;
        }
    }
    if (!firstLine.startsWith("#!"))
        return {};
    // "#!/usr/bin/env -S python3 -u" or "#!/bin/sh": the program's name,
    // without a version (python3.12).
    QStringList words = QString::fromUtf8(firstLine.mid(2)).simplified().split(u' ');
    if (!words.isEmpty() && words.first().endsWith(QLatin1String("/env")))
        words.removeFirst();
    while (!words.isEmpty() && words.first().startsWith(u'-'))
        words.removeFirst();
    if (words.isEmpty())
        return {};
    QString program = words.first().section(u'/', -1);
    program.remove(QRegularExpression(QStringLiteral("[0-9.]+$")));
    for (const Language &language : table()) {
        if (language.interpreters.contains(program))
            return language.name;
    }
    return {};
}

QString lineComment(const QString &language)
{
    static const QHash<QString, QString> comments{
        {QStringLiteral("C/C++"), QStringLiteral("//")},
        {QStringLiteral("C#"), QStringLiteral("//")},
        {QStringLiteral("Go"), QStringLiteral("//")},
        {QStringLiteral("Java/Kotlin"), QStringLiteral("//")},
        {QStringLiteral("JavaScript/TypeScript"), QStringLiteral("//")},
        {QStringLiteral("Rust"), QStringLiteral("//")},
        {QStringLiteral("Python"), QStringLiteral("#")},
        {QStringLiteral("Shell"), QStringLiteral("#")},
        {QStringLiteral("PowerShell"), QStringLiteral("#")},
        {QStringLiteral("Batch"), QStringLiteral("REM")},
        {QStringLiteral("YAML"), QStringLiteral("#")},
        {QStringLiteral("TOML"), QStringLiteral("#")},
        {QStringLiteral("INI/Config"), QStringLiteral("#")},
        {QStringLiteral("Makefile"), QStringLiteral("#")},
        {QStringLiteral("CMake"), QStringLiteral("#")},
        {QStringLiteral("SQL"), QStringLiteral("--")},
        {QStringLiteral("Lua"), QStringLiteral("--")},
        {QStringLiteral("Ruby"), QStringLiteral("#")},
        {QStringLiteral("Perl"), QStringLiteral("#")},
    };
    return comments.value(language);
}

QStringList languages()
{
    QStringList names;
    for (const Language &language : table())
        names.append(language.name);
    return names;
}

void applySyntax(ScintillaEditBase *editor, const QString &name, const QPalette &palette,
                 const QFont &font)
{
    const QByteArray family = font.family().toUtf8();
    const QColor text = palette.color(QPalette::Text);
    const QColor base = palette.color(QPalette::Base);
    editor->send(SCI_STYLERESETDEFAULT);
    editor->send(SCI_STYLESETFONT, STYLE_DEFAULT, sptr_t(family.constData()));
    editor->send(SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT,
                 sptr_t(qRound(font.pointSizeF() * SC_FONT_SIZE_MULTIPLIER)));
    editor->send(SCI_STYLESETFORE, STYLE_DEFAULT, rgb(text));
    editor->send(SCI_STYLESETBACK, STYLE_DEFAULT, rgb(base));
    // Every style, also those of the last lexer, starts as the default.
    editor->send(SCI_STYLECLEARALL);

    const QColor dim = palette.color(QPalette::PlaceholderText);
    const QColor margin = palette.color(QPalette::Window);
    editor->send(SCI_STYLESETFORE, STYLE_LINENUMBER, rgb(dim));
    editor->send(SCI_STYLESETBACK, STYLE_LINENUMBER, rgb(margin));
    editor->send(SCI_STYLESETFORE, STYLE_INDENTGUIDE, rgb(dim));
    editor->send(SCI_SETFOLDMARGINCOLOUR, 1, rgb(margin));
    editor->send(SCI_SETFOLDMARGINHICOLOUR, 1, rgb(margin));
    for (int marker = SC_MARKNUM_FOLDEREND; marker <= SC_MARKNUM_FOLDEROPEN; ++marker) {
        editor->send(SCI_MARKERSETFORE, marker, rgb(margin));
        editor->send(SCI_MARKERSETBACK, marker, rgb(dim));
    }

    QColor selection = palette.color(QPalette::Highlight);
    selection.setAlpha(110);
    editor->send(SCI_SETELEMENTCOLOUR, SC_ELEMENT_SELECTION_BACK, rgba(selection));
    selection.setAlpha(60);
    editor->send(SCI_SETELEMENTCOLOUR, SC_ELEMENT_SELECTION_INACTIVE_BACK, rgba(selection));
    editor->send(SCI_SETSELECTIONLAYER, SC_LAYER_UNDER_TEXT);
    editor->send(SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET, rgba(text));
    QColor caretLine = text;
    caretLine.setAlpha(isDark(palette) ? 18 : 12);
    editor->send(SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, rgba(caretLine));
    editor->send(SCI_SETCARETLINELAYER, SC_LAYER_UNDER_TEXT);

    const Language *language = find(name);
    if (!language) {
        editor->send(SCI_SETILEXER, 0, 0);
        return;
    }
    // Scintilla owns the lexer and styles the text lazily, as it is shown.
    editor->send(SCI_SETILEXER, 0, sptr_t(CreateLexer(language->lexer)));
    editor->send(SCI_SETPROPERTY, sptr_t("fold"), sptr_t("1"));
    for (const auto &[key, value] : language->properties)
        editor->send(SCI_SETPROPERTY, sptr_t(key), sptr_t(value));
    for (size_t i = 0; i < language->keywords.size(); ++i)
        editor->send(SCI_SETKEYWORDS, i, sptr_t(language->keywords[i]));
    const bool dark = isDark(palette);
    for (const auto &[style, kind] : language->styles) {
        editor->send(SCI_STYLESETFORE, style, rgb(color(kind, dark)));
        if (kind == Kind::Heading)
            editor->send(SCI_STYLESETBOLD, style, 1);
    }
}

} // namespace dirhatch
