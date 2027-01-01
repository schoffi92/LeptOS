# Markdown Guide

Welcome to the LeptOS Markdown editor. You edit on the left and see the
rendered result on the right. Press F5 (or View > Refresh) to update the
preview.

This document shows every element the editor understands, and names the
"section" each one becomes. Every section has its own font, colour and
size, which you can change under Settings > Section styles.

## Headings

Begin a line with one to six # signs. One # is a level-1 heading (the H1
section), ## is H2, and so on down to ######.

# This is H1
## This is H2
### This is H3
#### This is H4
##### This is H5
###### This is H6

## Paragraphs

Ordinary lines of text become paragraph sections. Separate paragraphs
with a blank line.

This is one paragraph, sitting on its own.

This is a second paragraph.

## Inline emphasis

Inside any text you can use **bold** with two asterisks, *italic* with
one asterisk, and `inline code` with backticks.

## Bullet lists

Start lines with - or * to make a bullet list (the list section):

- Apples
- Oranges
- Pears

## Numbered lists

Start lines with 1. 2. 3. to make a numbered list (the numbered section):

1. Wake up
2. Write some Markdown
3. Admire the preview

## Quotes

Begin a line with > for a blockquote (the quote section):

> A quote can run across
> several lines in a row.

## Code blocks

Fence a block of code with three backticks on their own line (the code
section):

```
int main(void) {
    return 0;
}
```

## Links and images

Write a link as [LeptOS](https://example.com) using `[text](url)` -- it
becomes the link section.

Write an image as ![a picture](picture.bmp) using `![alt](path)` -- it
becomes the image section.

## Tables

Separate columns with | and underline the header with dashes:

| Element   | Section  |
| --------- | -------- |
| # Title   | H1       |
| - item    | list     |
| > note    | quote    |

## Horizontal rule

Put three or more dashes on a line by themselves to draw a divider (the
rule section):

---

That is the whole language the editor supports. Start typing over this
guide, or open your own file with File > Open. Save your work with
File > Save.
